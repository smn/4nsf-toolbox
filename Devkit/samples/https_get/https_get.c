/*
 * https_get: fetch a URL over TLS 1.2 or 1.3 with mbedTLS on Windows CE.
 *
 *   https_get.exe https://host[:port]/path [options]
 *     -o FILE            write the response body here (default: https_get.out
 *                        next to the exe); the log goes to https_get.log
 *     --proxy HOST:PORT  go through an HTTP CONNECT proxy (the emulator has no
 *                        NIC: sertun.exe on 127.0.0.1:8443 relays over COM3:)
 *     --cafile FILE      trust this PEM bundle instead of the built-in roots
 *     --insecure         report but do not enforce certificate verification
 *     --debug N          mbedTLS debug level 0..4 into the log
 *     --quiet            no MessageBox at the end
 *
 * The transport is plain winsock (ws2.dll); mbedTLS only sees the BIO
 * callbacks. The built-in roots come from ca_bundle.c (Mozilla set).
 */
#include <winsock2.h>
#include <windows.h>
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <time.h>

#include "mbedtls/build_info.h"
#include "mbedtls/ssl.h"
#include "mbedtls/entropy.h"
#include "mbedtls/ctr_drbg.h"
#include "mbedtls/x509_crt.h"
#include "mbedtls/error.h"
#include "mbedtls/debug.h"
#include "mbedtls/net_sockets.h"   /* only for the MBEDTLS_ERR_NET_* codes */

int mbedtls_ce_init(void);          /* lib/mbedtls_ce.c: mutexes + PSA crypto for TLS 1.3 */
extern const char ca_bundle_pem[];
extern const unsigned int ca_bundle_pem_len;

static FILE *g_log;
static wchar_t g_dir[MAX_PATH];

static void logf_(const char *fmt, ...)
{
    char buf[1024];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof buf, fmt, ap);
    va_end(ap);
    if (g_log) {
        fprintf(g_log, "%s\n", buf);
        fflush(g_log);
    }
    wchar_t w[1100];
    wsprintfW(w, L"HTTPS: %hs", buf);
    OutputDebugStringW(w);
}

static const char *err(int rc)
{
    static char s[128];
    mbedtls_strerror(rc, s, sizeof s);
    return s;
}

static void ssl_dbg(void *ctx, int level, const char *file, int line, const char *str)
{
    (void) ctx;
    const char *base = strrchr(file, '/');
    logf_("dbg%d %s:%d %s", level, base ? base + 1 : file, line, str);
}

/* ---- transport ------------------------------------------------------------ */

static int bio_send(void *ctx, const unsigned char *buf, size_t len)
{
    int n = send(*(SOCKET *) ctx, (const char *) buf, (int) len, 0);
    if (n < 0) {
        int e = WSAGetLastError();
        if (e == WSAEWOULDBLOCK) return MBEDTLS_ERR_SSL_WANT_WRITE;
        logf_("send(%u) failed: %d", (unsigned) len, e);
        return MBEDTLS_ERR_NET_SEND_FAILED;
    }
    return n;
}

static int bio_recv(void *ctx, unsigned char *buf, size_t len)
{
    int n = recv(*(SOCKET *) ctx, (char *) buf, (int) len, 0);
    if (n < 0) {
        int e = WSAGetLastError();
        if (e == WSAEWOULDBLOCK) return MBEDTLS_ERR_SSL_WANT_READ;
        if (e == WSAETIMEDOUT) return MBEDTLS_ERR_SSL_TIMEOUT;
        logf_("recv failed: %d", e);
        return MBEDTLS_ERR_NET_RECV_FAILED;
    }
    return n;
}

static SOCKET tcp_connect(const char *host, int port)
{
    struct sockaddr_in sa;
    memset(&sa, 0, sizeof sa);
    sa.sin_family = AF_INET;
    sa.sin_port = htons((u_short) port);
    sa.sin_addr.s_addr = inet_addr(host);   /* literal address first: no DNS without a NIC */
    if (sa.sin_addr.s_addr == INADDR_NONE) {
        struct hostent *he = gethostbyname(host);
        if (!he) {
            logf_("gethostbyname(%s) failed: %d", host, WSAGetLastError());
            return INVALID_SOCKET;
        }
        memcpy(&sa.sin_addr, he->h_addr_list[0], 4);
    }
    SOCKET s = socket(AF_INET, SOCK_STREAM, 0);
    DWORD to = 30000;
    setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, (const char *) &to, sizeof to);
    if (connect(s, (struct sockaddr *) &sa, sizeof sa) != 0) {
        logf_("connect(%s:%d) failed: %d", inet_ntoa(sa.sin_addr), port, WSAGetLastError());
        closesocket(s);
        return INVALID_SOCKET;
    }
    logf_("connected to %s:%d (%s)", host, port, inet_ntoa(sa.sin_addr));
    return s;
}

/* HTTP CONNECT through a proxy; returns 0 when the tunnel is up */
static int proxy_connect(SOCKET s, const char *host, int port)
{
    char req[512], resp[1024];
    int n = snprintf(req, sizeof req, "CONNECT %s:%d HTTP/1.1\r\nHost: %s:%d\r\n\r\n", host, port, host, port);
    if (send(s, req, n, 0) != n) return -1;
    int got = 0;
    while (got < (int) sizeof resp - 1) {
        n = recv(s, resp + got, sizeof resp - 1 - got, 0);
        if (n <= 0) return -1;
        got += n;
        resp[got] = 0;
        if (strstr(resp, "\r\n\r\n")) break;
    }
    char *eol = strstr(resp, "\r\n");
    if (eol) *eol = 0;
    logf_("proxy: %s", resp);
    return strstr(resp, " 200 ") ? 0 : -1;
}

/* ---- helpers --------------------------------------------------------------- */

static char *read_file(const wchar_t *path, size_t *len)
{
    HANDLE h = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL);
    if (h == INVALID_HANDLE_VALUE) return NULL;
    DWORD size = GetFileSize(h, NULL), n = 0;
    char *buf = calloc(1, size + 1);
    if (buf) ReadFile(h, buf, size, &n, NULL);
    CloseHandle(h);
    *len = n + 1; /* PEM parsing wants the NUL counted */
    return buf;
}

static void to_utf8(const wchar_t *w, char *out, size_t n)
{
    WideCharToMultiByte(CP_UTF8, 0, w, -1, out, (int) n, NULL, NULL);
}

static int parse_url(const char *url, char *host, size_t hn, int *port, char *path, size_t pn)
{
    if (strncmp(url, "https://", 8) != 0) return -1;
    const char *p = url + 8, *slash = strchr(p, '/');
    size_t hl = slash ? (size_t) (slash - p) : strlen(p);
    if (hl == 0 || hl >= hn) return -1;
    memcpy(host, p, hl); host[hl] = 0;
    *port = 443;
    char *colon = strchr(host, ':');
    if (colon) { *colon = 0; *port = atoi(colon + 1); }
    snprintf(path, pn, "%s", slash && *slash ? slash : "/");
    return 0;
}

/* ---- main ------------------------------------------------------------------ */

int WINAPI WinMain(HINSTANCE hInst, HINSTANCE hPrev, LPWSTR cmdline, int show)
{
    (void) hInst; (void) hPrev; (void) show;
    int argc = 0;
    wchar_t **argv = NULL;
    /* split the command line on spaces (no quoting needed for our use) */
    {
        static wchar_t copy[2048], *p;
        wcsncpy(copy, cmdline ? cmdline : L"", 2047);
        argv = calloc(64, sizeof *argv);
        for (p = copy; *p && argc < 63;) {
            while (*p == L' ') p++;
            if (!*p) break;
            argv[argc++] = p;
            while (*p && *p != L' ') p++;
            if (*p) *p++ = 0;
        }
    }

    GetModuleFileNameW(NULL, g_dir, MAX_PATH);
    { wchar_t *bs = wcsrchr(g_dir, L'\\'); if (bs) bs[1] = 0; }
    wchar_t logpath[MAX_PATH], outpath[MAX_PATH], cafile[MAX_PATH] = L"";
    wsprintfW(logpath, L"%shttps_get.log", g_dir);
    wsprintfW(outpath, L"%shttps_get.out", g_dir);
    g_log = _wfopen(logpath, L"w");

    char url[512] = "", proxy_host[128] = "";
    int proxy_port = 0, insecure = 0, debug = 0, quiet = 0;
    for (int i = 0; i < argc; i++) {
        if (!wcscmp(argv[i], L"-o") && i + 1 < argc) wcsncpy(outpath, argv[++i], MAX_PATH - 1);
        else if (!wcscmp(argv[i], L"--cafile") && i + 1 < argc) wcsncpy(cafile, argv[++i], MAX_PATH - 1);
        else if (!wcscmp(argv[i], L"--proxy") && i + 1 < argc) {
            char hp[160]; to_utf8(argv[++i], hp, sizeof hp);
            char *c = strchr(hp, ':');
            if (c) { *c = 0; proxy_port = atoi(c + 1); }
            snprintf(proxy_host, sizeof proxy_host, "%s", hp);
        }
        else if (!wcscmp(argv[i], L"--insecure")) insecure = 1;
        else if (!wcscmp(argv[i], L"--quiet")) quiet = 1;
        else if (!wcscmp(argv[i], L"--debug") && i + 1 < argc) debug = (int) wcstol(argv[++i], NULL, 10);
        else if (!url[0]) to_utf8(argv[i], url, sizeof url);
    }
    if (!url[0]) snprintf(url, sizeof url, "https://www.howsmyssl.com/a/check");

    char host[256], path[512];
    int port;
    if (parse_url(url, host, sizeof host, &port, path, sizeof path) != 0) {
        logf_("bad url: %s", url);
        if (!quiet) MessageBoxW(NULL, L"usage: https_get.exe https://host/path [-o FILE] [--proxy H:P] [--cafile F] [--insecure]", L"https_get", MB_OK);
        return 2;
    }
    {
        time_t now = time(NULL);
        struct tm *t = gmtime(&now);
        logf_("https_get %s  clock %04d-%02d-%02d %02d:%02d UTC  mbedtls %s", url,
              t->tm_year + 1900, t->tm_mon + 1, t->tm_mday, t->tm_hour, t->tm_min, MBEDTLS_VERSION_STRING);
    }

    WSADATA wsa;
    WSAStartup(MAKEWORD(2, 2), &wsa);

    if (mbedtls_ce_init() != 0) logf_("mbedtls_ce_init failed");
    mbedtls_entropy_context entropy;
    mbedtls_ctr_drbg_context drbg;
    mbedtls_ssl_context ssl;
    mbedtls_ssl_config conf;
    mbedtls_x509_crt cacert;
    mbedtls_entropy_init(&entropy);
    mbedtls_ctr_drbg_init(&drbg);
    mbedtls_ssl_init(&ssl);
    mbedtls_ssl_config_init(&conf);
    mbedtls_x509_crt_init(&cacert);
    mbedtls_debug_set_threshold(debug);

    int rc, exitcode = 1;
    SOCKET s = INVALID_SOCKET;
    DWORD t0 = GetTickCount(), t_conn = 0, t_hs = 0, t_done = 0;
    char summary[512] = "";
    size_t body_bytes = 0;
    char status[128] = "";

    rc = mbedtls_ctr_drbg_seed(&drbg, mbedtls_entropy_func, &entropy, (const unsigned char *) "https_get", 9);
    if (rc) { logf_("ctr_drbg_seed: %s", err(rc)); goto done; }

    if (cafile[0]) {
        size_t n;
        char *pem = read_file(cafile, &n);
        if (!pem) { logf_("cannot read --cafile"); goto done; }
        rc = mbedtls_x509_crt_parse(&cacert, (const unsigned char *) pem, n);
        free(pem);
    } else {
        rc = mbedtls_x509_crt_parse(&cacert, (const unsigned char *) ca_bundle_pem, ca_bundle_pem_len);
    }
    if (rc < 0) { logf_("x509_crt_parse: %s", err(rc)); goto done; }
    {
        int ncerts = 0;
        for (mbedtls_x509_crt *c = &cacert; c; c = c->next) ncerts++;
        logf_("CA roots loaded: %d (%d rejected) in %lu ms", ncerts, rc, GetTickCount() - t0);
    }

    rc = mbedtls_ssl_config_defaults(&conf, MBEDTLS_SSL_IS_CLIENT, MBEDTLS_SSL_TRANSPORT_STREAM, MBEDTLS_SSL_PRESET_DEFAULT);
    if (rc) { logf_("ssl_config_defaults: %s", err(rc)); goto done; }
    mbedtls_ssl_conf_authmode(&conf, insecure ? MBEDTLS_SSL_VERIFY_OPTIONAL : MBEDTLS_SSL_VERIFY_REQUIRED);
    mbedtls_ssl_conf_ca_chain(&conf, &cacert, NULL);
    mbedtls_ssl_conf_rng(&conf, mbedtls_ctr_drbg_random, &drbg);
    mbedtls_ssl_conf_dbg(&conf, ssl_dbg, NULL);
    mbedtls_ssl_conf_read_timeout(&conf, 30000);

    rc = mbedtls_ssl_setup(&ssl, &conf);
    if (rc) { logf_("ssl_setup: %s", err(rc)); goto done; }
    rc = mbedtls_ssl_set_hostname(&ssl, host);
    if (rc) { logf_("ssl_set_hostname: %s", err(rc)); goto done; }

    if (proxy_port) {
        s = tcp_connect(proxy_host, proxy_port);
        if (s == INVALID_SOCKET) goto done;
        if (proxy_connect(s, host, port) != 0) { logf_("proxy CONNECT failed"); goto done; }
    } else {
        s = tcp_connect(host, port);
        if (s == INVALID_SOCKET) goto done;
    }
    t_conn = GetTickCount();
    mbedtls_ssl_set_bio(&ssl, &s, bio_send, bio_recv, NULL);

    while ((rc = mbedtls_ssl_handshake(&ssl)) != 0) {
        if (rc != MBEDTLS_ERR_SSL_WANT_READ && rc != MBEDTLS_ERR_SSL_WANT_WRITE) {
            logf_("handshake failed: %s", err(rc));
            if (rc == MBEDTLS_ERR_X509_CERT_VERIFY_FAILED) {
                char vrfy[512];
                mbedtls_x509_crt_verify_info(vrfy, sizeof vrfy, "  ", mbedtls_ssl_get_verify_result(&ssl));
                logf_("verify result:\n%s", vrfy);
            }
            goto done;
        }
    }
    t_hs = GetTickCount();
    {
        uint32_t flags = mbedtls_ssl_get_verify_result(&ssl);
        const mbedtls_x509_crt *peer = mbedtls_ssl_get_peer_cert(&ssl);
        char info[1024] = "";
        if (peer) mbedtls_x509_crt_info(info, sizeof info, "  ", peer);
        logf_("handshake ok: %s, %s, verify=0x%08lx%s", mbedtls_ssl_get_version(&ssl),
              mbedtls_ssl_get_ciphersuite(&ssl), (unsigned long) flags, flags ? " (NOT trusted)" : " (trusted)");
        if (flags) {
            char vrfy[512];
            mbedtls_x509_crt_verify_info(vrfy, sizeof vrfy, "  ", flags);
            logf_("%s", vrfy);
        }
        logf_("peer certificate:\n%s", info);
    }

    {
        char req[1024];
        int n = snprintf(req, sizeof req, "GET %s HTTP/1.1\r\nHost: %s\r\nUser-Agent: https_get-ce/1.0 mbedtls/%s\r\nConnection: close\r\n\r\n",
                         path, host, MBEDTLS_VERSION_STRING);
        for (int off = 0; off < n;) {
            rc = mbedtls_ssl_write(&ssl, (const unsigned char *) req + off, n - off);
            if (rc == MBEDTLS_ERR_SSL_WANT_READ || rc == MBEDTLS_ERR_SSL_WANT_WRITE) continue;
            if (rc < 0) { logf_("ssl_write: %s", err(rc)); goto done; }
            off += rc;
        }
    }

    {
        HANDLE out = CreateFileW(outpath, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
        unsigned char buf[4096];
        char hdr[8192];
        int hdr_len = 0, in_body = 0;
        for (;;) {
            rc = mbedtls_ssl_read(&ssl, buf, sizeof buf);
            if (rc == MBEDTLS_ERR_SSL_WANT_READ || rc == MBEDTLS_ERR_SSL_WANT_WRITE) continue;
            if (rc == MBEDTLS_ERR_SSL_PEER_CLOSE_NOTIFY || rc == 0) break;
            if (rc < 0) { logf_("ssl_read: %s", err(rc)); break; }
            DWORD w;
            if (!in_body) {
                /* collect the header; whatever follows it in this chunk is body */
                int room = (int) sizeof hdr - 1 - hdr_len;
                int take = rc < room ? rc : room;
                memcpy(hdr + hdr_len, buf, take);
                hdr_len += take; hdr[hdr_len] = 0;
                char *end = strstr(hdr, "\r\n\r\n");
                if (!end) {
                    if (room == take) { logf_("response header too large"); break; }
                    continue;
                }
                in_body = 1;
                char *eol = strstr(hdr, "\r\n");
                *eol = 0; snprintf(status, sizeof status, "%s", hdr); *eol = '\r';
                logf_("response: %s (%d header bytes)", status, (int) (end + 4 - hdr));
                int rest = hdr_len - (int) (end + 4 - hdr);  /* body bytes that landed in hdr */
                if (out != INVALID_HANDLE_VALUE && rest) WriteFile(out, end + 4, rest, &w, NULL);
                if (out != INVALID_HANDLE_VALUE && rc > take) WriteFile(out, buf + take, rc - take, &w, NULL);
                body_bytes += rest + (rc - take);
                continue;
            }
            if (out != INVALID_HANDLE_VALUE) WriteFile(out, buf, rc, &w, NULL);
            body_bytes += rc;
        }
        if (out != INVALID_HANDLE_VALUE) CloseHandle(out);
    }
    t_done = GetTickCount();
    mbedtls_ssl_close_notify(&ssl);
    logf_("body: %lu bytes -> %ls", (unsigned long) body_bytes, outpath);
    logf_("timing: connect %lu ms, handshake %lu ms, transfer %lu ms", t_conn - t0, t_hs - t_conn, t_done - t_hs);
    exitcode = status[0] ? 0 : 1;

done:
    if (s != INVALID_SOCKET) closesocket(s);
    mbedtls_ssl_free(&ssl);
    mbedtls_ssl_config_free(&conf);
    mbedtls_x509_crt_free(&cacert);
    mbedtls_ctr_drbg_free(&drbg);
    mbedtls_entropy_free(&entropy);
    WSACleanup();
    snprintf(summary, sizeof summary, "%s\n%s\n%s\n%lu body bytes, handshake %lu ms\nlog: https_get.log",
             url, exitcode == 0 ? "OK" : "FAILED (see log)", status, (unsigned long) body_bytes,
             t_hs && t_conn ? t_hs - t_conn : 0);
    logf_("exit %d", exitcode);
    if (g_log) fclose(g_log);
    if (!quiet) {
        wchar_t w[600];
        wsprintfW(w, L"%hs", summary);
        MessageBoxW(NULL, w, L"https_get", MB_OK | (exitcode ? MB_ICONERROR : MB_ICONINFORMATION));
    }
    return exitcode;
}
