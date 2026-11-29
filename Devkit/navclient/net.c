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
extern const char ca_bundle_pem[];
extern const unsigned int ca_bundle_pem_len;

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
static CRITICAL_SECTION g_lock, g_rnglock, g_hslock;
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
    return n < 0 ? MBEDTLS_ERR_NET_SEND_FAILED : n;
}

static int bio_recv(void *ctx, unsigned char *buf, size_t len)
{
    int n = recv(*(SOCKET *) ctx, (char *) buf, (int) len, 0);
    if (n < 0) return WSAGetLastError() == WSAETIMEDOUT ? MBEDTLS_ERR_SSL_TIMEOUT : MBEDTLS_ERR_NET_RECV_FAILED;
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
        n = c->tls ? mbedtls_ssl_read(&c->ssl, c->rb, sizeof c->rb) : recv(c->s, (char *) c->rb, sizeof c->rb, 0);
    } while (n == MBEDTLS_ERR_SSL_WANT_READ || n == MBEDTLS_ERR_SSL_WANT_WRITE);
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

static SOCKET tcp_connect(const char *host, int port)
{
    struct sockaddr_in sa;
    SOCKET s;
    DWORD to = (DWORD) cfg.net_timeout * 1000;
    memset(&sa, 0, sizeof sa);
    sa.sin_family = AF_INET;
    sa.sin_port = htons((u_short) port);
    sa.sin_addr.s_addr = inet_addr(host);
    if (sa.sin_addr.s_addr == INADDR_NONE) {
        struct hostent *he = gethostbyname(host);
        if (!he) return INVALID_SOCKET;
        memcpy(&sa.sin_addr, he->h_addr_list[0], 4);
    }
    s = socket(AF_INET, SOCK_STREAM, 0);
    setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, (const char *) &to, sizeof to);
    setsockopt(s, SOL_SOCKET, SO_SNDTIMEO, (const char *) &to, sizeof to);
    if (connect(s, (struct sockaddr *) &sa, sizeof sa) != 0) { closesocket(s); return INVALID_SOCKET; }
    return s;
}

static int conn_open(conn_t *c, const char *host, int port, int tls)
{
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
        /* one handshake at a time: they share the CA keys and the CPU */
        EnterCriticalSection(&g_hslock);
        do rc = mbedtls_ssl_handshake(&c->ssl);
        while (rc == MBEDTLS_ERR_SSL_WANT_READ || rc == MBEDTLS_ERR_SSL_WANT_WRITE);
        LeaveCriticalSection(&g_hslock);
        if (rc) {
            char e[100];
            mbedtls_strerror(rc, e, sizeof e);
            nlog("net: TLS handshake with %s failed: %s", host, e);
            goto fail;
        }
    }
    if (tls) nlog("net: %s %s %s", host, mbedtls_ssl_get_version(&c->ssl), mbedtls_ssl_get_ciphersuite(&c->ssl));
    strncpy(c->host, host, sizeof c->host - 1);
    c->host[sizeof c->host - 1] = 0;
    c->port = port;
    c->open = 1;
    return 0;
fail:
    conn_close(c);
    return -1;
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
                if (GetTickCount() - g_conn[i].last > 50000) { conn_close(&g_conn[i]); continue; }  /* stale */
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

/* one request on an open connection; returns 0 and *keep, or -1 */
static int exchange(conn_t *c, const char *host, const char *path, http_resp_t *r, int *keep)
{
    char line[1024], *req;
    int n, clen = -1, chunked = 0, close_ = 0;
    size_t reqlen = strlen(path) + strlen(host) + 256;
    req = malloc(reqlen);
    if (!req) return -1;
    n = snprintf(req, reqlen, "GET %s HTTP/1.1\r\nHost: %s\r\nUser-Agent: %s\r\nAccept: */*\r\nConnection: keep-alive\r\n\r\n",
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

    for (attempt = 0; attempt < 2; attempt++) {
        int reused, keep = 0, rc;
        conn_t *c = conn_take(host, port, tls, attempt > 0, &reused);
        if (!c) { Sleep(200); continue; }
        if (!reused && conn_open(c, host, port, tls) != 0) {
            conn_release(c, 0);
            break;
        }
        rc = exchange(c, host, path, r, &keep);
        if (cfg.net_debug || rc != 0)
            nlog("net: %s%.40s -> rc %d status %d len %d keep %d reused %d", host, path, rc, r->status, r->len, keep, reused);
        conn_release(c, rc == 0 && keep);
        if (rc == 0) {
            InterlockedExchange(&net_fail_streak, 0);
            net_last_ok = GetTickCount() | 1;
            return 0;
        }
        free(r->body);
        memset(r, 0, sizeof *r);
        if (!reused) break;             /* a fresh connection failed: give up */
    }
    InterlockedIncrement(&net_fail_streak);
    return -1;
}
