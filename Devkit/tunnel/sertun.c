/*
 * sertun: TCP-over-serial tunnel for the emulator, which has no network card.
 *
 *   sertun.exe [COM3:] [8443]
 *
 * Guest to host: listens on 127.0.0.1:8443 as a minimal HTTP CONNECT proxy
 * and relays each connection over the serial port to tunnel.py on the host,
 * which opens the real TCP connection. Any program that can use an HTTP
 * proxy (https_get.exe --proxy 127.0.0.1:8443) reaches the internet this way.
 * Host to guest: tunnel.py --forward 8080:8080 makes a host port reach a
 * server that listens in the guest.
 *
 * Up to 16 connections share the line. Frames, both directions:
 *     A5 type channel len_lo len_hi payload
 *   1 CONNECT "host:port" (guest asks)   2 OK   3 FAIL "reason"
 *   4 DATA bytes   5 CLOSE   6 RCONNECT "port" (host asks for 127.0.0.1:port)
 *   7 RESET (sent by either side when it starts: forget all channels)
 * Channels 0-7 are opened by the guest, 8-15 by the host.
 */
#include <winsock2.h>
#include <windows.h>
#include <stdio.h>
#include <string.h>
#include <stdlib.h>

enum { F_CONNECT = 1, F_OK, F_FAIL, F_DATA, F_CLOSE, F_RCONNECT, F_RESET };
#define NCHAN 16
#define MAXDATA 2048

/*
 * Channel life cycle: each side sends CLOSE exactly once, when its socket is
 * done; a channel number is free again only when CLOSE went both ways (a FAIL
 * answer to CONNECT/RCONNECT ends the channel at once). Without this a late
 * frame of an old connection would hit the next one that reuses the number.
 * Nothing here depends on a timeout in the guest: the host answers every
 * CONNECT and every CLOSE, and it has the reliable clock.
 */
typedef struct {
    volatile LONG used;
    SOCKET s;
    CRITICAL_SECTION slock;         /* guards s against close while the reader sends */
    HANDLE answer;                  /* OK/FAIL/CLOSE arrived for a pending CONNECT */
    HANDLE peer_done;               /* the host's CLOSE (or FAIL) arrived */
    volatile int ok;
    char reason[128];
} chan_t;

static HANDLE g_com;
static CRITICAL_SECTION g_wlock;
static chan_t g_ch[NCHAN];

static void dbg(const char *fmt, ...)
{
    char buf[512]; wchar_t w[560];
    va_list ap; va_start(ap, fmt); vsnprintf(buf, sizeof buf, fmt, ap); va_end(ap);
    wsprintfW(w, L"SERTUN: [%lu] %hs", GetTickCount() / 100 % 100000, buf);
    OutputDebugStringW(w);
}

static int send_frame(int type, int ch, const void *payload, int len)
{
    unsigned char f[5 + MAXDATA];
    DWORD n;
    int ok;
    f[0] = 0xA5; f[1] = (unsigned char) type; f[2] = (unsigned char) ch;
    f[3] = (unsigned char) len; f[4] = (unsigned char) (len >> 8);
    if (len) memcpy(f + 5, payload, len);
    EnterCriticalSection(&g_wlock);
    ok = WriteFile(g_com, f, 5 + len, &n, NULL) && (int) n == 5 + len;
    LeaveCriticalSection(&g_wlock);
    return ok;
}

static void com_read_exact(unsigned char *p, int len)
{
    DWORD n;
    while (len > 0) {
        if (!ReadFile(g_com, p, len, &n, NULL)) { Sleep(50); continue; }
        p += n; len -= (int) n;
    }
}

static void chan_begin(int ch, SOCKET s)
{
    chan_t *c = &g_ch[ch];
    ResetEvent(c->answer); ResetEvent(c->peer_done);
    c->ok = 0; c->reason[0] = 0;
    EnterCriticalSection(&c->slock);
    c->s = s;
    LeaveCriticalSection(&c->slock);
}

static void chan_close_socket(int ch)
{
    chan_t *c = &g_ch[ch];
    EnterCriticalSection(&c->slock);
    if (c->s != INVALID_SOCKET) closesocket(c->s);
    c->s = INVALID_SOCKET;
    LeaveCriticalSection(&c->slock);
}

/* socket -> serial until the socket ends, then close the channel in an orderly way */
static void pump_up(int ch)
{
    chan_t *c = &g_ch[ch];
    char data[MAXDATA];
    DWORD total = 0;
    int why = 0;
    for (;;) {
        int n = recv(c->s, data, sizeof data, 0);
        if (n <= 0) { why = n < 0 ? WSAGetLastError() : 0; break; }
        if (!send_frame(F_DATA, ch, data, n)) { why = -1; break; }
        total += n;
    }
    (void) why;
    chan_close_socket(ch);
    send_frame(F_CLOSE, ch, NULL, 0);
    WaitForSingleObject(c->peer_done, INFINITE);
    dbg("ch %d closed, %lu bytes up", ch, total);
    InterlockedExchange(&c->used, 0);
}

static DWORD WINAPI rconnect_thread(LPVOID arg)
{
    pump_up((int) (INT_PTR) arg);
    return 0;
}

/* one thread reads the serial line and feeds the sockets */
static DWORD WINAPI reader(LPVOID arg)
{
    static unsigned char buf[65536];
    (void) arg;
    for (;;) {
        unsigned char hdr[5];
        com_read_exact(hdr, 1);
        if (hdr[0] != 0xA5) continue;                 /* resync */
        com_read_exact(hdr + 1, 4);
        int type = hdr[1], ch = hdr[2] & (NCHAN - 1), len = hdr[3] | (hdr[4] << 8);
        if (len) com_read_exact(buf, len);
        chan_t *c = &g_ch[ch];
        switch (type) {
        case F_OK: c->ok = 1; SetEvent(c->answer); break;
        case F_FAIL:
            memcpy(c->reason, buf, len < 127 ? len : 127); c->reason[len < 127 ? len : 127] = 0;
            c->ok = 0; SetEvent(c->peer_done); SetEvent(c->answer); break;
        case F_DATA:
            EnterCriticalSection(&c->slock);
            if (c->used && c->s != INVALID_SOCKET) {
                int off = 0;
                while (off < len) {
                    int n = send(c->s, (const char *) buf + off, len - off, 0);
                    if (n <= 0) break;
                    off += n;
                }
            }
            LeaveCriticalSection(&c->slock);
            break;
        case F_CLOSE:
            EnterCriticalSection(&c->slock);
            if (c->used && c->s != INVALID_SOCKET) shutdown(c->s, SD_BOTH);   /* wakes pump_up */
            LeaveCriticalSection(&c->slock);
            SetEvent(c->peer_done);
            SetEvent(c->answer);
            break;
        case F_RESET:                       /* the host side restarted: end everything */
            for (int i = 0; i < NCHAN; i++) {
                chan_t *x = &g_ch[i];
                EnterCriticalSection(&x->slock);
                if (x->s != INVALID_SOCKET) shutdown(x->s, SD_BOTH);
                LeaveCriticalSection(&x->slock);
                x->ok = 0;
                SetEvent(x->peer_done);
                SetEvent(x->answer);
            }
            dbg("reset by the host");
            break;
        case F_RCONNECT: {
            struct sockaddr_in sa;
            SOCKET s;
            buf[len] = 0;
            memset(&sa, 0, sizeof sa);
            sa.sin_family = AF_INET; sa.sin_port = htons((u_short) atoi((char *) buf));
            sa.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
            s = socket(AF_INET, SOCK_STREAM, 0);
            if (c->used || connect(s, (struct sockaddr *) &sa, sizeof sa) != 0) {
                closesocket(s);
                send_frame(F_FAIL, ch, "refused", 7);
                dbg("ch %d: host wants 127.0.0.1:%s, refused", ch, buf);
            } else {
                InterlockedExchange(&c->used, 1);
                chan_begin(ch, s);
                send_frame(F_OK, ch, NULL, 0);
                dbg("ch %d: host connected to 127.0.0.1:%s", ch, buf);
                CloseHandle(CreateThread(NULL, 0, rconnect_thread, (LPVOID) (INT_PTR) ch, 0, NULL));
            }
            break;
        }
        }
    }
    return 0;
}

/* a local client: speak CONNECT, then relay */
static DWORD WINAPI serve(LPVOID arg)
{
    SOCKET s = (SOCKET) (UINT_PTR) arg;
    char req[1024] = "", target[256] = "";
    int got = 0, n, ch;
    chan_t *c;
    while (!strstr(req, "\r\n\r\n") && got < (int) sizeof req - 1) {
        n = recv(s, req + got, sizeof req - 1 - got, 0);
        if (n <= 0) { closesocket(s); return 0; }
        got += n; req[got] = 0;
    }
    if (sscanf(req, "CONNECT %255s", target) != 1) {
        const char *bad = "HTTP/1.1 400 Bad Request\r\n\r\n";
        send(s, bad, (int) strlen(bad), 0);
        closesocket(s);
        return 0;
    }
    for (ch = 0; ch < 8; ch++)
        if (InterlockedCompareExchange(&g_ch[ch].used, 1, 0) == 0) break;
    if (ch == 8) {
        const char *busy = "HTTP/1.1 503 Too Many Connections\r\n\r\n";
        send(s, busy, (int) strlen(busy), 0);
        closesocket(s);
        return 0;
    }
    c = &g_ch[ch];
    chan_begin(ch, s);
    dbg("ch %d: CONNECT %s", ch, target);
    send_frame(F_CONNECT, ch, target, (int) strlen(target));
    WaitForSingleObject(c->answer, INFINITE);          /* the host answers OK or FAIL within its own timeout */
    if (!c->ok) {
        char msg[300];
        snprintf(msg, sizeof msg, "HTTP/1.1 502 Bad Gateway\r\nX-Reason: %.120s\r\n\r\n",
                 c->reason[0] ? c->reason : "tunnel reset");
        send(s, msg, (int) strlen(msg), 0);
        dbg("ch %d: connect failed (%s)", ch, c->reason[0] ? c->reason : "tunnel reset");
        chan_close_socket(ch);
        InterlockedExchange(&c->used, 0);
        return 0;
    }
    {
        const char *ok = "HTTP/1.1 200 Connection established\r\n\r\n";
        send(s, ok, (int) strlen(ok), 0);
    }
    pump_up(ch);
    return 0;
}

int WINAPI WinMain(HINSTANCE hInst, HINSTANCE hPrev, LPWSTR cmdline, int show)
{
    (void) hInst; (void) hPrev; (void) show;
    wchar_t port[16] = L"COM3:";
    int tcp_port = 8443, i;
    if (cmdline && *cmdline) {
        wchar_t *sp = wcschr(cmdline, L' ');
        if (sp) { *sp = 0; tcp_port = (int) wcstol(sp + 1, NULL, 10); }
        wcsncpy(port, cmdline, 15);
    }
    InitializeCriticalSection(&g_wlock);
    for (i = 0; i < NCHAN; i++) {
        g_ch[i].s = INVALID_SOCKET;
        InitializeCriticalSection(&g_ch[i].slock);
        g_ch[i].answer = CreateEventW(NULL, TRUE, FALSE, NULL);
        g_ch[i].peer_done = CreateEventW(NULL, TRUE, FALSE, NULL);
    }
    g_com = CreateFileW(port, GENERIC_READ | GENERIC_WRITE, 0, NULL, OPEN_EXISTING, 0, NULL);
    if (g_com == INVALID_HANDLE_VALUE) { dbg("cannot open %ls (%lu)", port, GetLastError()); return 1; }
    DCB dcb; memset(&dcb, 0, sizeof dcb); dcb.DCBlength = sizeof dcb;
    GetCommState(g_com, &dcb);
    dcb.BaudRate = 115200; dcb.ByteSize = 8; dcb.Parity = NOPARITY; dcb.StopBits = ONESTOPBIT;
    dcb.fBinary = 1; dcb.fOutxCtsFlow = 0; dcb.fRtsControl = RTS_CONTROL_ENABLE; dcb.fDtrControl = DTR_CONTROL_ENABLE;
    SetCommState(g_com, &dcb);
    COMMTIMEOUTS cto; memset(&cto, 0, sizeof cto);
    cto.ReadIntervalTimeout = 10; cto.ReadTotalTimeoutConstant = 500;
    SetCommTimeouts(g_com, &cto);

    WSADATA wsa; WSAStartup(MAKEWORD(2, 2), &wsa);
    SOCKET l = socket(AF_INET, SOCK_STREAM, 0);
    struct sockaddr_in sa; memset(&sa, 0, sizeof sa);
    sa.sin_family = AF_INET; sa.sin_port = htons((u_short) tcp_port); sa.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    if (bind(l, (struct sockaddr *) &sa, sizeof sa) != 0 || listen(l, 8) != 0) {
        dbg("bind/listen on 127.0.0.1:%d failed (%d)", tcp_port, WSAGetLastError()); return 1;
    }
    send_frame(F_RESET, 0, NULL, 0);
    CloseHandle(CreateThread(NULL, 0, reader, NULL, 0, NULL));
    dbg("CONNECT proxy on 127.0.0.1:%d via %ls", tcp_port, port);
    for (;;) {
        SOCKET c = accept(l, NULL, NULL);
        if (c == INVALID_SOCKET) break;
        CloseHandle(CreateThread(NULL, 0, serve, (LPVOID) (UINT_PTR) c, 0, NULL));
    }
    return 0;
}
