/*
 * sertun: TCP-over-serial tunnel for the emulator, which has no network card.
 *
 *   sertun.exe [COM3:] [8443]
 *
 * Listens on 127.0.0.1:8443 as a minimal HTTP CONNECT proxy and relays one
 * connection at a time over the serial port to tunnel.py on the host, which
 * opens the real TCP connection. Any program that can use an HTTP proxy
 * (https_get.exe --proxy 127.0.0.1:8443) reaches the internet this way.
 *
 * Frames on the wire, both directions:  A5 type len_lo len_hi payload
 *   1 CONNECT "host:port"   2 CONNECT_OK   3 CONNECT_FAIL "reason"
 *   4 DATA bytes            5 CLOSE
 */
#include <winsock2.h>
#include <windows.h>
#include <stdio.h>
#include <string.h>
#include <stdlib.h>

enum { F_CONNECT = 1, F_OK, F_FAIL, F_DATA, F_CLOSE };

static HANDLE g_com;
static CRITICAL_SECTION g_wlock;
static volatile int g_closed;   /* host side closed the current relay */

static void dbg(const char *fmt, ...)
{
    char buf[512]; wchar_t w[560];
    va_list ap; va_start(ap, fmt); vsnprintf(buf, sizeof buf, fmt, ap); va_end(ap);
    wsprintfW(w, L"SERTUN: %hs", buf);
    OutputDebugStringW(w);
}

static int com_write(const void *p, int len)
{
    DWORD n;
    int ok;
    EnterCriticalSection(&g_wlock);
    ok = WriteFile(g_com, p, len, &n, NULL) && (int) n == len;
    LeaveCriticalSection(&g_wlock);
    return ok;
}

static int send_frame(int type, const void *payload, int len)
{
    unsigned char hdr[4] = { 0xA5, (unsigned char) type, (unsigned char) len, (unsigned char) (len >> 8) };
    return com_write(hdr, 4) && (len == 0 || com_write(payload, len));
}

static int com_read_exact(unsigned char *p, int len, DWORD timeout_ms)
{
    DWORD start = GetTickCount(), n;
    while (len > 0) {
        if (!ReadFile(g_com, p, len, &n, NULL)) return 0;
        p += n; len -= (int) n;
        if (len > 0 && timeout_ms && GetTickCount() - start > timeout_ms) return 0;
    }
    return 1;
}

/* read one frame; returns type, payload in buf (max 65535), len in *plen. 0 = timeout/error */
static int recv_frame(unsigned char *buf, int *plen, DWORD timeout_ms)
{
    unsigned char hdr[4];
    DWORD start = GetTickCount();
    for (;;) {
        if (!com_read_exact(hdr, 1, 500)) {
            if (timeout_ms && GetTickCount() - start > timeout_ms) return 0;
            continue;
        }
        if (hdr[0] != 0xA5) continue;          /* resync */
        if (!com_read_exact(hdr + 1, 3, 2000)) return 0;
        *plen = hdr[2] | (hdr[3] << 8);
        if (*plen && !com_read_exact(buf, *plen, 5000)) return 0;
        return hdr[1];
    }
}

static SOCKET g_client;

/* serial -> TCP */
static DWORD WINAPI serial_to_tcp(LPVOID arg)
{
    (void) arg;
    static unsigned char buf[65536];
    int len;
    for (;;) {
        int t = recv_frame(buf, &len, 0);
        if (t == F_DATA) {
            int off = 0;
            while (off < len) {
                int n = send(g_client, (const char *) buf + off, len - off, 0);
                if (n <= 0) { g_closed = 1; return 0; }
                off += n;
            }
        } else if (t == F_CLOSE || t == 0) {
            g_closed = 1;
            shutdown(g_client, SD_BOTH);
            return 0;
        }
    }
}

static void serve(SOCKET c)
{
    char req[1024] = "";
    int got = 0, n;
    while (!strstr(req, "\r\n\r\n") && got < (int) sizeof req - 1) {
        n = recv(c, req + got, sizeof req - 1 - got, 0);
        if (n <= 0) { dbg("client went away before CONNECT"); return; }
        got += n; req[got] = 0;
    }
    char target[256] = "";
    if (sscanf(req, "CONNECT %255s", target) != 1) {
        const char *bad = "HTTP/1.1 400 Bad Request\r\n\r\n";
        send(c, bad, (int) strlen(bad), 0);
        dbg("not a CONNECT request");
        return;
    }
    dbg("CONNECT %s", target);
    send_frame(F_CONNECT, target, (int) strlen(target));
    static unsigned char buf[65536];
    int len;
    int t = recv_frame(buf, &len, 30000);
    if (t != F_OK) {
        char msg[400];
        buf[len < 255 ? len : 255] = 0;   /* reason is at most 255 chars */
        snprintf(msg, sizeof msg, "HTTP/1.1 502 Bad Gateway\r\nX-Reason: %.255s\r\n\r\n", t == F_FAIL ? (char *) buf : "no answer from host");
        send(c, msg, (int) strlen(msg), 0);
        dbg("connect failed: %s", t == F_FAIL ? (char *) buf : "timeout");
        return;
    }
    const char *ok = "HTTP/1.1 200 Connection established\r\n\r\n";
    send(c, ok, (int) strlen(ok), 0);

    g_client = c; g_closed = 0;
    HANDLE th = CreateThread(NULL, 0, serial_to_tcp, NULL, 0, NULL);
    /* TCP -> serial */
    unsigned char data[4096];
    DWORD total_up = 0, total_down = 0;
    for (;;) {
        n = recv(c, (char *) data, sizeof data, 0);
        if (n <= 0) break;   /* closed (or reset right after close_notify: normal) */
        if (!send_frame(F_DATA, data, n)) break;
        total_up += n;
    }
    if (!g_closed) send_frame(F_CLOSE, NULL, 0);
    /* let the reader thread finish (host answers CLOSE with CLOSE) */
    if (WaitForSingleObject(th, 3000) == WAIT_TIMEOUT) TerminateThread(th, 0);
    CloseHandle(th);
    (void) total_down;
    dbg("relay done, %lu bytes up", total_up);
}

int WINAPI WinMain(HINSTANCE hInst, HINSTANCE hPrev, LPWSTR cmdline, int show)
{
    (void) hInst; (void) hPrev; (void) show;
    wchar_t port[16] = L"COM3:";
    int tcp_port = 8443;
    if (cmdline && *cmdline) {
        wchar_t *sp = wcschr(cmdline, L' ');
        if (sp) { *sp = 0; tcp_port = (int) wcstol(sp + 1, NULL, 10); }
        wcsncpy(port, cmdline, 15);
    }
    InitializeCriticalSection(&g_wlock);
    g_com = CreateFileW(port, GENERIC_READ | GENERIC_WRITE, 0, NULL, OPEN_EXISTING, 0, NULL);
    if (g_com == INVALID_HANDLE_VALUE) { dbg("cannot open %ls (%lu)", port, GetLastError()); return 1; }
    DCB dcb; memset(&dcb, 0, sizeof dcb); dcb.DCBlength = sizeof dcb;
    GetCommState(g_com, &dcb);
    dcb.BaudRate = 115200; dcb.ByteSize = 8; dcb.Parity = NOPARITY; dcb.StopBits = ONESTOPBIT;
    dcb.fBinary = 1; dcb.fOutxCtsFlow = 0; dcb.fRtsControl = RTS_CONTROL_ENABLE; dcb.fDtrControl = DTR_CONTROL_ENABLE;
    SetCommState(g_com, &dcb);
    COMMTIMEOUTS cto; memset(&cto, 0, sizeof cto);
    cto.ReadIntervalTimeout = 20; cto.ReadTotalTimeoutConstant = 200;
    SetCommTimeouts(g_com, &cto);

    WSADATA wsa; WSAStartup(MAKEWORD(2, 2), &wsa);
    SOCKET l = socket(AF_INET, SOCK_STREAM, 0);
    struct sockaddr_in sa; memset(&sa, 0, sizeof sa);
    sa.sin_family = AF_INET; sa.sin_port = htons((u_short) tcp_port); sa.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    if (bind(l, (struct sockaddr *) &sa, sizeof sa) != 0 || listen(l, 2) != 0) {
        dbg("bind/listen on 127.0.0.1:%d failed (%d)", tcp_port, WSAGetLastError()); return 1;
    }
    dbg("CONNECT proxy on 127.0.0.1:%d via %ls", tcp_port, port);
    for (;;) {
        SOCKET c = accept(l, NULL, NULL);
        if (c == INVALID_SOCKET) break;
        serve(c);
        closesocket(c);
    }
    return 0;
}
