/*
 * net.c: blocking HTTP/1.1 GET over winsock, TLS 1.2 through mbedTLS, with a
 * small pool of keep-alive connections so tiles and routes do not pay a
 * handshake each. Optional HTTP CONNECT proxy (the emulator's serial tunnel).
 * Safe to call from several threads; each call owns one connection.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "nav.h"
#include "mbedtls/build_info.h"
#include "mbedtls/ssl.h"
#include "mbedtls/entropy.h"
#include "mbedtls/ctr_drbg.h"
#include "mbedtls/x509_crt.h"
#include "mbedtls/error.h"
#include "mbedtls/net_sockets.h"

int mbedtls_ce_init(void);
/* the inflate of stb_image (compiled in tiles.c), for gzip answers */
char *stbi_zlib_decode_noheader_malloc(const char *buffer, int len, int *outlen);
extern const char ca_bundle_pem[];
extern const unsigned int ca_bundle_pem_len;

volatile LONG net_urgent;
volatile LONG net_fail_streak;
volatile DWORD net_last_ok;

#define NCONN 6
typedef struct {
    int open, busy, tls, port;
    char host[128];
    SOCKET s;
    mbedtls_ssl_context ssl;
    DWORD last;
    /* read buffer */
    unsigned char rb[4096];
    int rpos, rlen;
} conn_t;

static conn_t g_conn[NCONN];
static CRITICAL_SECTION g_lock, g_rnglock, g_hslock, g_sesslock;

/* TLS sessions to resume, one per server: a resumed handshake needs no
 * certificate chain, which is most of the seconds a full one costs here */
#define NSESS 6
static struct { char host[128]; int have; DWORD when; mbedtls_ssl_session s; } g_sess[NSESS];

static void sess_save(mbedtls_ssl_context *ssl, const char *host)
{
    int i, slot = 0;
    EnterCriticalSection(&g_sesslock);
    for (i = 0; i < NSESS; i++) {
        if (g_sess[i].have && !strcmp(g_sess[i].host, host)) { slot = i; break; }
        if (!g_sess[i].have) slot = i;
        else if (g_sess[slot].have && g_sess[i].when < g_sess[slot].when) slot = i;
    }
    if (g_sess[slot].have) mbedtls_ssl_session_free(&g_sess[slot].s);
    mbedtls_ssl_session_init(&g_sess[slot].s);
    g_sess[slot].have = mbedtls_ssl_get_session(ssl, &g_sess[slot].s) == 0;
    if (!g_sess[slot].have) mbedtls_ssl_session_free(&g_sess[slot].s);
    strncpy(g_sess[slot].host, host, sizeof g_sess[slot].host - 1);
    g_sess[slot].when = GetTickCount();
    LeaveCriticalSection(&g_sesslock);
}

/* offer the stored session of this server, if any; 1 when one was set */
static int sess_offer(mbedtls_ssl_context *ssl, const char *host)
{
    int i, used = 0;
    EnterCriticalSection(&g_sesslock);
    for (i = 0; i < NSESS; i++)
        if (g_sess[i].have && !strcmp(g_sess[i].host, host)) {
            used = mbedtls_ssl_set_session(ssl, &g_sess[i].s) == 0;
            break;
        }
    LeaveCriticalSection(&g_sesslock);
    return used;
}

static void sess_drop(const char *host)
{
    int i;
    EnterCriticalSection(&g_sesslock);
    for (i = 0; i < NSESS; i++)
        if (g_sess[i].have && !strcmp(g_sess[i].host, host)) { mbedtls_ssl_session_free(&g_sess[i].s); g_sess[i].have = 0; }
    LeaveCriticalSection(&g_sesslock);
}

/* the handshake, one step at a time, noting the steps that take long: "s3:1200"
 * is 1.2 s in mbedTLS handshake state 3 (waiting for the server counts too) */
static int handshake_timed(mbedtls_ssl_context *ssl, char *out, int n)
{
    int rc = 0, o = 0;
    out[0] = 0;
    while (!mbedtls_ssl_is_handshake_over(ssl)) {
        int st = (int) ssl->MBEDTLS_PRIVATE(state);
        DWORD t = GetTickCount();
        rc = mbedtls_ssl_handshake_step(ssl);
        t = GetTickCount() - t;
        if (t >= 100 && o < n - 20) o += snprintf(out + o, n - o, " s%d:%lu", st, t);
        if (rc == MBEDTLS_ERR_SSL_WANT_READ || rc == MBEDTLS_ERR_SSL_WANT_WRITE) { rc = 0; continue; }
        if (rc) break;
    }
    return rc;
}
static mbedtls_entropy_context g_entropy;
static mbedtls_ctr_drbg_context g_drbg;
static mbedtls_ssl_config g_conf;
static mbedtls_x509_crt g_ca;
static int g_tls_ready;

static int rng(void *ctx, unsigned char *out, size_t len)
{
    int rc;
    (void) ctx;
    EnterCriticalSection(&g_rnglock);
    rc = mbedtls_ctr_drbg_random(&g_drbg, out, len);
    LeaveCriticalSection(&g_rnglock);
    return rc;
}

static int bio_send(void *ctx, const unsigned char *buf, size_t len)
{
    int n = send(*(SOCKET *) ctx, (const char *) buf, (int) len, 0);
    if (n < 0 && cfg.net_debug) nlog("net: send failed %d", WSAGetLastError());
    return n < 0 ? MBEDTLS_ERR_NET_SEND_FAILED : n;
}

/* recv with a timeout of our own: SO_RCVTIMEO is not honoured by every
 * Windows CE stack, and a dial-up link that drops leaves a socket that never
 * reports anything. Returns bytes, 0 when closed, -1 on error, -2 on timeout. */
static int sock_recv(SOCKET s, char *buf, int len)
{
    fd_set rd;
    struct timeval tv;
    int n;
    FD_ZERO(&rd); FD_SET(s, &rd);
    tv.tv_sec = cfg.net_timeout; tv.tv_usec = 0;
    n = select(0, &rd, NULL, NULL, &tv);
    if (n == 0) { if (cfg.net_debug) nlog("net: no data for %d s, giving up on the connection", cfg.net_timeout); return -2; }
    if (n < 0) { if (cfg.net_debug) nlog("net: select failed %d", WSAGetLastError()); return -1; }
    n = recv(s, buf, len, 0);
    if (n < 0) {
        int e = WSAGetLastError();
        if (cfg.net_debug) nlog("net: recv failed %d", e);
        return e == WSAETIMEDOUT ? -2 : -1;
    }
    return n;
}

static int bio_recv(void *ctx, unsigned char *buf, size_t len)
{
    int n = sock_recv(*(SOCKET *) ctx, (char *) buf, (int) len);
    if (n < 0) return n == -2 ? MBEDTLS_ERR_SSL_TIMEOUT : MBEDTLS_ERR_NET_RECV_FAILED;
    return n;
}

void net_init(void)
{
    WSADATA wsa;
    int rc;
    WSAStartup(MAKEWORD(2, 2), &wsa);
    InitializeCriticalSection(&g_lock);
    InitializeCriticalSection(&g_rnglock);
    InitializeCriticalSection(&g_hslock);
    InitializeCriticalSection(&g_sesslock);
    if (mbedtls_ce_init() != 0) nlog("net: PSA crypto init failed");
    mbedtls_entropy_init(&g_entropy);
    mbedtls_ctr_drbg_init(&g_drbg);
    mbedtls_ssl_config_init(&g_conf);
    mbedtls_x509_crt_init(&g_ca);
    rc = mbedtls_ctr_drbg_seed(&g_drbg, mbedtls_entropy_func, &g_entropy, (const unsigned char *) "navclient", 9);
    if (rc) { nlog("net: rng seed failed -0x%04x", -rc); return; }
    if (cfg.cafile[0]) {
        wchar_t w[MAX_PATH];
        HANDLE h;
        to_wide(cfg.cafile, w, MAX_PATH);
        h = CreateFileW(w, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL);
        if (h != INVALID_HANDLE_VALUE) {
            DWORD size = GetFileSize(h, NULL), n = 0;
            char *pem = calloc(1, size + 1);
            ReadFile(h, pem, size, &n, NULL);
            CloseHandle(h);
            rc = mbedtls_x509_crt_parse(&g_ca, (const unsigned char *) pem, n + 1);
            free(pem);
        } else rc = -1;
    } else {
        rc = mbedtls_x509_crt_parse(&g_ca, (const unsigned char *) ca_bundle_pem, ca_bundle_pem_len);
    }
    if (rc < 0) { nlog("net: CA roots failed -0x%04x", -rc); return; }
    mbedtls_ssl_config_defaults(&g_conf, MBEDTLS_SSL_IS_CLIENT, MBEDTLS_SSL_TRANSPORT_STREAM, MBEDTLS_SSL_PRESET_DEFAULT);
    mbedtls_ssl_conf_authmode(&g_conf, MBEDTLS_SSL_VERIFY_REQUIRED);
    mbedtls_ssl_conf_ca_chain(&g_conf, &g_ca, NULL);
    mbedtls_ssl_conf_rng(&g_conf, rng, NULL);
    {
        /* x25519 first: the cheapest key exchange for this processor */
        static const uint16_t groups[] = { MBEDTLS_SSL_IANA_TLS_GROUP_X25519, MBEDTLS_SSL_IANA_TLS_GROUP_SECP256R1,
                                           MBEDTLS_SSL_IANA_TLS_GROUP_SECP384R1, MBEDTLS_SSL_IANA_TLS_GROUP_NONE };
        mbedtls_ssl_conf_groups(&g_conf, groups);
    }
    /* TLS 1.3 servers hand out session tickets after the handshake; c_fill stores them */
    mbedtls_ssl_conf_tls13_enable_signal_new_session_tickets(&g_conf, MBEDTLS_SSL_TLS1_3_SIGNAL_NEW_SESSION_TICKETS_ENABLED);
    g_tls_ready = 1;
    nlog("net: TLS ready, mbedtls %s", MBEDTLS_VERSION_STRING);
}

static void conn_close(conn_t *c)
{
    if (c->tls) mbedtls_ssl_free(&c->ssl);
    if (c->s != INVALID_SOCKET) closesocket(c->s);
    c->s = INVALID_SOCKET;
    c->open = 0; c->tls = 0;
}

static int c_write(conn_t *c, const char *buf, int len)
{
    int off = 0;
    while (off < len) {
        int n = c->tls ? mbedtls_ssl_write(&c->ssl, (const unsigned char *) buf + off, len - off)
                       : send(c->s, buf + off, len - off, 0);
        if (n == MBEDTLS_ERR_SSL_WANT_READ || n == MBEDTLS_ERR_SSL_WANT_WRITE) continue;
        if (n <= 0) return -1;
        off += n;
    }
    return 0;
}

/* fill the read buffer; >0 bytes, 0 closed, <0 error */
static int c_fill(conn_t *c)
{
    int n;
    do {
        n = c->tls ? mbedtls_ssl_read(&c->ssl, c->rb, sizeof c->rb) : sock_recv(c->s, (char *) c->rb, sizeof c->rb);
        if (c->tls && n == MBEDTLS_ERR_SSL_RECEIVED_NEW_SESSION_TICKET) sess_save(&c->ssl, c->host);
    } while (n == MBEDTLS_ERR_SSL_WANT_READ || n == MBEDTLS_ERR_SSL_WANT_WRITE || n == MBEDTLS_ERR_SSL_RECEIVED_NEW_SESSION_TICKET);
    if (n == MBEDTLS_ERR_SSL_PEER_CLOSE_NOTIFY) n = 0;
    c->rpos = 0; c->rlen = n > 0 ? n : 0;
    return n;
}

static int c_getc(conn_t *c)
{
    if (c->rpos >= c->rlen && c_fill(c) <= 0) return -1;
    return c->rb[c->rpos++];
}

static int c_read(conn_t *c, char *out, int len)
{
    int got = 0;
    while (got < len) {
        if (c->rpos >= c->rlen) {
            int n = c_fill(c);
            if (n <= 0) return got ? got : n;
        }
        int take = c->rlen - c->rpos;
        if (take > len - got) take = len - got;
        memcpy(out + got, c->rb + c->rpos, take);
        c->rpos += take; got += take;
    }
    return got;
}

static int c_line(conn_t *c, char *out, int n)
{
    int len = 0, ch;
    while ((ch = c_getc(c)) >= 0) {
        if (ch == '\n') {
            if (len && out[len - 1] == '\r') len--;
            out[len] = 0;
            return len;
        }
        if (len < n - 1) out[len++] = (char) ch;
    }
    return -1;
}

/* failures are logged a few times, then only with net_debug: without a link every request fails */
static int quiet(void)
{
    static LONG said;
    return !cfg.net_debug && InterlockedIncrement(&said) > 5;
}

static SOCKET tcp_connect(const char *host, int port)
{
    struct sockaddr_in sa;
    SOCKET s;
    DWORD to = (DWORD) cfg.net_timeout * 1000, t0 = GetTickCount(), t1;
    u_long nb = 1;
    fd_set wr, ex;
    struct timeval tv;
    int n;
    memset(&sa, 0, sizeof sa);
    sa.sin_family = AF_INET;
    sa.sin_port = htons((u_short) port);
    sa.sin_addr.s_addr = inet_addr(host);
    if (sa.sin_addr.s_addr == INADDR_NONE) {
        struct hostent *he = gethostbyname(host);
        if (!he) {
            if (!quiet()) nlog("net: cannot resolve %s (error %d after %lu ms)", host, WSAGetLastError(), GetTickCount() - t0);
            return INVALID_SOCKET;
        }
        memcpy(&sa.sin_addr, he->h_addr_list[0], 4);
    }
    t1 = GetTickCount();
    s = socket(AF_INET, SOCK_STREAM, 0);
    if (s == INVALID_SOCKET) { nlog("net: socket() failed %d", WSAGetLastError()); return s; }
    setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, (const char *) &to, sizeof to);
    setsockopt(s, SOL_SOCKET, SO_SNDTIMEO, (const char *) &to, sizeof to);
    /* connect without blocking so that a dead link costs net_timeout, not the stack's minutes */
    ioctlsocket(s, FIONBIO, &nb);
    if (connect(s, (struct sockaddr *) &sa, sizeof sa) != 0 && WSAGetLastError() != WSAEWOULDBLOCK) {
        if (!quiet()) nlog("net: connect to %s (%s) failed %d", host, inet_ntoa(sa.sin_addr), WSAGetLastError());
        closesocket(s);
        return INVALID_SOCKET;
    }
    FD_ZERO(&wr); FD_SET(s, &wr); FD_ZERO(&ex); FD_SET(s, &ex);
    tv.tv_sec = cfg.net_timeout; tv.tv_usec = 0;
    n = select(0, NULL, &wr, &ex, &tv);
    if (n <= 0 || !FD_ISSET(s, &wr)) {
        int e = 0, el = sizeof e;
        getsockopt(s, SOL_SOCKET, SO_ERROR, (char *) &e, &el);
        if (!quiet()) nlog("net: connect to %s (%s) %s, error %d after %lu ms", host, inet_ntoa(sa.sin_addr),
                           n == 0 ? "timed out" : "failed", e, GetTickCount() - t1);
        closesocket(s);
        return INVALID_SOCKET;
    }
    nb = 0;
    ioctlsocket(s, FIONBIO, &nb);
    if (cfg.net_debug) nlog("net: %s is %s, lookup %lu ms, connect %lu ms", host, inet_ntoa(sa.sin_addr), t1 - t0, GetTickCount() - t1);
    return s;
}

static int conn_open_once(conn_t *c, const char *host, int port, int tls, int resume, int *resumed)
{
    DWORD hs0 = 0;
    char steps[160] = "";
    *resumed = 0;
    c->s = INVALID_SOCKET; c->tls = 0; c->rpos = c->rlen = 0;
    if (cfg.proxy_port) {
        char req[300], line[300];
        int n, ok = 0;
        c->s = tcp_connect(cfg.proxy_host, cfg.proxy_port);
        if (c->s == INVALID_SOCKET) { nlog("net: cannot reach the proxy %s:%d", cfg.proxy_host, cfg.proxy_port); return -1; }
        n = snprintf(req, sizeof req, "CONNECT %s:%d HTTP/1.1\r\nHost: %s:%d\r\n\r\n", host, port, host, port);
        if (send(c->s, req, n, 0) != n) { nlog("net: proxy send failed %d", WSAGetLastError()); goto fail; }
        if (c_line(c, line, sizeof line) < 0) { nlog("net: proxy did not answer (%d)", WSAGetLastError()); goto fail; }
        ok = strstr(line, " 200") != NULL;
        if (!ok) nlog("net: proxy says '%s' for %s", line, host);
        while ((n = c_line(c, line, sizeof line)) > 0) {}
        if (n < 0) nlog("net: proxy answer cut short");
        if (!ok || n < 0) goto fail;
    } else {
        c->s = tcp_connect(host, port);
        if (c->s == INVALID_SOCKET) return -1;
    }
    if (tls) {
        int rc;
        if (!g_tls_ready) { nlog("net: TLS not initialised"); goto fail; }
        mbedtls_ssl_init(&c->ssl);
        c->tls = 1;
        if ((rc = mbedtls_ssl_setup(&c->ssl, &g_conf)) != 0 || (rc = mbedtls_ssl_set_hostname(&c->ssl, host)) != 0) {
            nlog("net: ssl setup failed -0x%04x", -rc);
            goto fail;
        }
        mbedtls_ssl_set_bio(&c->ssl, &c->s, bio_send, bio_recv, NULL);
        if (resume) *resumed = sess_offer(&c->ssl, host);
        /* one handshake at a time: they share the CA keys and the CPU */
        EnterCriticalSection(&g_hslock);
        hs0 = GetTickCount();
        rc = handshake_timed(&c->ssl, steps, sizeof steps);
        hs0 = GetTickCount() - hs0;
        LeaveCriticalSection(&g_hslock);
        if (rc) {
            char e[100];
            mbedtls_strerror(rc, e, sizeof e);
            nlog("net: TLS handshake with %s failed after %lu ms%s: %s", host, hs0, *resumed ? " (offered a stored session)" : "", e);
            goto fail;
        }
    }
    if (tls) nlog("net: %s %s %s, handshake %lu ms%s, steps:%s", host, mbedtls_ssl_get_version(&c->ssl),
                  mbedtls_ssl_get_ciphersuite(&c->ssl), hs0, *resumed ? " (offered a stored session)" : "", steps);
    strncpy(c->host, host, sizeof c->host - 1);
    c->host[sizeof c->host - 1] = 0;
    c->port = port;
    c->open = 1;
    return 0;
fail:
    conn_close(c);
    return -1;
}

static int conn_open(conn_t *c, const char *host, int port, int tls)
{
    int resumed;
    if (conn_open_once(c, host, port, tls, 1, &resumed) == 0) return 0;
    if (!resumed) return -1;
    /* the stored session may be what the server did not like: once more without it */
    sess_drop(host);
    return conn_open_once(c, host, port, tls, 0, &resumed);
}

/* take an idle connection to host:port, or a free slot (evicting the oldest idle one) */
static conn_t *conn_take(const char *host, int port, int tls, int fresh, int *reused)
{
    conn_t *c = NULL, *victim = NULL;
    int i;
    *reused = 0;
    EnterCriticalSection(&g_lock);
    if (!fresh)
        for (i = 0; i < NCONN; i++)
            if (g_conn[i].open && !g_conn[i].busy && g_conn[i].port == port && g_conn[i].tls == tls &&
                !strcmp(g_conn[i].host, host)) {
                if (GetTickCount() - g_conn[i].last > 110000) { conn_close(&g_conn[i]); continue; }  /* stale */
                c = &g_conn[i]; *reused = 1; break;
            }
    if (!c) {
        for (i = 0; i < NCONN; i++) {
            if (g_conn[i].busy) continue;
            if (!g_conn[i].open) { c = &g_conn[i]; break; }
            if (!victim || g_conn[i].last < victim->last) victim = &g_conn[i];
        }
        if (!c && victim) { conn_close(victim); c = victim; }
    }
    if (c) c->busy = 1;
    LeaveCriticalSection(&g_lock);
    return c;
}

static void conn_release(conn_t *c, int keep)
{
    EnterCriticalSection(&g_lock);
    if (!keep) conn_close(c);
    c->last = GetTickCount();
    c->busy = 0;
    LeaveCriticalSection(&g_lock);
}

void url_encode(const char *in, char *out, int outlen)
{
    static const char hex[] = "0123456789ABCDEF";
    int o = 0;
    for (; *in && o < outlen - 4; in++) {
        unsigned char c = (unsigned char) *in;
        if ((c >= '0' && c <= '9') || (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || c == '-' || c == '_' || c == '.' || c == '~')
            out[o++] = (char) c;
        else { out[o++] = '%'; out[o++] = hex[c >> 4]; out[o++] = hex[c & 15]; }
    }
    out[o] = 0;
}

/* A gzip answer, unpacked in place: the link on the device carries about a
 * kilobyte a second, and JSON shrinks to a quarter. Returns 0, or -1 if the
 * body is not what it claims to be. */
static int gunzip(http_resp_t *r)
{
    const unsigned char *p = (const unsigned char *) r->body;
    int n = r->len, off = 10, outlen = 0, flags;
    char *out;
    if (n < 18 || p[0] != 0x1f || p[1] != 0x8b || p[2] != 8) return -1;
    flags = p[3];
    if (flags & 4) { if (off + 2 > n) return -1; off += 2 + (p[off] | (p[off + 1] << 8)); }       /* extra field */
    if (flags & 8) { while (off < n && p[off]) off++; off++; }                                    /* file name */
    if (flags & 16) { while (off < n && p[off]) off++; off++; }                                   /* comment */
    if (flags & 2) off += 2;                                                                      /* header checksum */
    if (off >= n - 8) return -1;
    out = stbi_zlib_decode_noheader_malloc(r->body + off, n - off - 8, &outlen);
    if (!out) return -1;
    free(r->body);
    r->body = realloc(out, outlen + 1);           /* callers expect a terminating zero */
    if (!r->body) { free(out); r->len = 0; return -1; }
    r->body[outlen] = 0;
    r->packed = n;
    r->len = outlen;
    return 0;
}

/* one request on an open connection; returns 0 and *keep, or -1 */
static int exchange(conn_t *c, const char *host, const char *path, http_resp_t *r, int *keep)
{
    char line[2048], *req;
    int n, clen = -1, chunked = 0, close_ = 0, gz = 0;
    size_t reqlen = strlen(path) + strlen(host) + 256;
    req = malloc(reqlen);
    if (!req) return -1;
    n = snprintf(req, reqlen, "GET %s HTTP/1.1\r\nHost: %s\r\nUser-Agent: %s\r\nAccept: */*\r\nAccept-Encoding: gzip\r\nConnection: keep-alive\r\n\r\n",
                 path, host, cfg.user_agent);
    n = c_write(c, req, n);
    free(req);
    if (n < 0) return -1;
    if (c_line(c, line, sizeof line) < 0) return -1;
    if (strncmp(line, "HTTP/1.", 7) != 0) return -1;
    r->status = atoi(line + 9);
    if (line[7] == '0') close_ = 1;
    while ((n = c_line(c, line, sizeof line)) > 0) {
        char *v = strchr(line, ':');
        if (!v) continue;
        *v++ = 0;
        while (*v == ' ') v++;
        if (!_stricmp(line, "Content-Length")) clen = atoi(v);
        else if (!_stricmp(line, "Transfer-Encoding") && strstr(v, "chunked")) chunked = 1;
        else if (!_stricmp(line, "Connection") && !_strnicmp(v, "close", 5)) close_ = 1;
        else if (!_stricmp(line, "Content-Type")) { strncpy(r->ctype, v, sizeof r->ctype - 1); }
        else if (!_stricmp(line, "Location")) { strncpy(r->location, v, sizeof r->location - 1); }
        else if (!_stricmp(line, "Content-Encoding") && strstr(v, "gzip")) gz = 1;
    }
    if (n < 0) return -1;
    if (r->status == 204 || r->status == 304) clen = 0;
    if (chunked) {
        int cap = 16384, len = 0;
        char *body = malloc(cap);
        for (;;) {
            int size;
            if (!body || c_line(c, line, sizeof line) < 0) { free(body); return -1; }
            size = (int) strtol(line, NULL, 16);
            if (size <= 0) break;
            if (len + size + 1 > cap) {
                while (len + size + 1 > cap) cap *= 2;
                body = realloc(body, cap);
                if (!body) return -1;
            }
            if (c_read(c, body + len, size) != size) { free(body); return -1; }
            len += size;
            c_line(c, line, sizeof line);       /* CRLF after the chunk */
        }
        while ((n = c_line(c, line, sizeof line)) > 0) {}   /* trailers */
        body[len] = 0;
        r->body = body; r->len = len;
    } else if (clen >= 0) {
        char *body = malloc(clen + 1);
        if (!body) return -1;
        if (clen && c_read(c, body, clen) != clen) { free(body); return -1; }
        body[clen] = 0;
        r->body = body; r->len = clen;
    } else {
        int cap = 16384, len = 0;
        char *body = malloc(cap);
        close_ = 1;
        while (body) {
            if (len + 4096 + 1 > cap) { cap *= 2; body = realloc(body, cap); if (!body) return -1; }
            n = c_read(c, body + len, 4096);
            if (n <= 0) break;
            len += n;
        }
        if (!body) return -1;
        body[len] = 0;
        r->body = body; r->len = len;
    }
    *keep = !close_;
    if (gz && r->len > 0 && gunzip(r) != 0) { nlog("net: %s sent a gzip answer that does not unpack", host); return -1; }
    return 0;
}

int http_get(const char *url, http_resp_t *r)
{
    char host[128];
    const char *p, *path;
    int tls, port, attempt;
    size_t hl;
    memset(r, 0, sizeof *r);
    if (!strncmp(url, "https://", 8)) { tls = 1; port = 443; p = url + 8; }
    else if (!strncmp(url, "http://", 7)) { tls = 0; port = 80; p = url + 7; }
    else return -1;
    path = strchr(p, '/');
    hl = path ? (size_t) (path - p) : strlen(p);
    if (hl == 0 || hl >= sizeof host) return -1;
    memcpy(host, p, hl); host[hl] = 0;
    { char *c = strchr(host, ':'); if (c) { *c = 0; port = atoi(c + 1); } }
    if (!path) path = "/";

    for (attempt = 0; attempt < 3; attempt++) {
        int reused, keep = 0, rc;
        DWORD t0;
        conn_t *c = conn_take(host, port, tls, attempt > 0, &reused);
        if (!c) { Sleep(200); continue; }
        if (!reused && conn_open(c, host, port, tls) != 0) {
            conn_release(c, 0);
            break;
        }
        t0 = GetTickCount();
        rc = exchange(c, host, path, r, &keep);
        if (cfg.net_debug || rc != 0)
            nlog("net: %s%.40s -> rc %d status %d len %d (%d on the wire) keep %d reused %d, %lu ms", host, path, rc, r->status,
                 r->len, r->packed ? r->packed : r->len, keep, reused, GetTickCount() - t0);
        conn_release(c, rc == 0 && keep);
        if (rc == 0) {
            InterlockedExchange(&net_fail_streak, 0);
            net_last_ok = GetTickCount() | 1;
            return 0;
        }
        free(r->body);
        memset(r, 0, sizeof *r);
        /* A fresh connection that got no answer: once more, the link on the device
         * drops out for seconds at a time and takes the requests in flight with it. */
        if (!reused && attempt > 0) break;
    }
    InterlockedIncrement(&net_fail_streak);
    return -1;
}
