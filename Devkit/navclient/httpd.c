/*
 * httpd.c: a very small HTTP server so a phone on the same link can send a
 * destination without any app:
 *
 *   GET /                     a page with a text box (open it in the phone's browser)
 *   GET /nav?q=ADDRESS        navigate to an address or place name
 *   GET /nav?lat=..&lon=..    navigate to coordinates (optional &name=..)
 *   GET /stop                 end guidance
 *   GET /status               JSON: position, route, next manoeuvre
 *   GET /steps                the instructions of the current route as text
 *
 * An iOS Shortcut needs one "Get contents of URL" action on /nav.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "nav.h"

static HWND g_notify;

static void url_decode(char *s)
{
    char *o = s;
    for (; *s; s++) {
        if (*s == '+') *o++ = ' ';
        else if (*s == '%' && s[1] && s[2]) {
            char h[3] = { s[1], s[2], 0 };
            *o++ = (char) strtol(h, NULL, 16);
            s += 2;
        } else *o++ = *s;
    }
    *o = 0;
}

static int param(const char *query, const char *key, char *out, int n)
{
    size_t kl = strlen(key);
    const char *p = query;
    while (p && *p) {
        if (!strncmp(p, key, kl) && p[kl] == '=') {
            const char *v = p + kl + 1, *e = strchr(v, '&');
            size_t l = e ? (size_t) (e - v) : strlen(v);
            if (l >= (size_t) n) l = n - 1;
            memcpy(out, v, l); out[l] = 0;
            url_decode(out);
            return 1;
        }
        p = strchr(p, '&');
        if (p) p++;
    }
    out[0] = 0;
    return 0;
}

static void reply(SOCKET c, int code, const char *ctype, const char *body)
{
    char hdr[256];
    int n = snprintf(hdr, sizeof hdr, "HTTP/1.1 %d %s\r\nContent-Type: %s; charset=utf-8\r\nContent-Length: %d\r\n"
                     "Access-Control-Allow-Origin: *\r\nConnection: close\r\n\r\n",
                     code, code == 200 ? "OK" : "Error", ctype, (int) strlen(body));
    send(c, hdr, n, 0);
    send(c, body, (int) strlen(body), 0);
}

static const char k_page[] =
    "<!doctype html><meta name=viewport content='width=device-width,initial-scale=1'>"
    "<title>Send to car</title><body style='font:18px sans-serif;margin:1.2em'>"
    "<h3>Send a destination to the car</h3>"
    "<form action=/nav><input name=q placeholder='Address or place' autofocus style='font-size:18px;width:100%;padding:.5em'>"
    "<p><button style='font-size:18px;padding:.5em 1.5em'>Navigate</button></form>"
    "<p><a href=/stop>Stop guidance</a> &middot; <a href=/status>Status</a></body>";

static void handle(SOCKET c)
{
    char req[2048], *path, *query, *sp;
    int got = 0, n;
    DWORD to = (DWORD) cfg.net_timeout * 1000;
    setsockopt(c, SOL_SOCKET, SO_RCVTIMEO, (const char *) &to, sizeof to);
    req[0] = 0;
    while (!strstr(req, "\r\n\r\n") && got < (int) sizeof req - 1) {
        n = recv(c, req + got, sizeof req - 1 - got, 0);
        if (n <= 0) return;
        got += n; req[got] = 0;
    }
    if (strncmp(req, "GET ", 4) != 0) { reply(c, 405, "text/plain", "GET only\n"); return; }
    path = req + 4;
    sp = strchr(path, ' ');
    if (sp) *sp = 0;
    query = strchr(path, '?');
    if (query) *query++ = 0;
    else query = "";
    nlog("http: %s ?%s", path, query);

    if (!strcmp(path, "/")) reply(c, 200, "text/html", k_page);
    else if (!strcmp(path, "/status")) {
        char js[900];
        app_status_json(js, sizeof js);
        reply(c, 200, "application/json", js);
    } else if (!strcmp(path, "/steps")) {
        char *txt = malloc(16384);
        app_steps_text(txt, 16384);
        reply(c, 200, "text/plain", txt);
        free(txt);
    } else if (!strcmp(path, "/stop")) {
        PostMessageW(g_notify, WM_APP_STOP, 0, 0);
        reply(c, 200, "text/plain", "Guidance stopped.\n");
    } else if (!strcmp(path, "/nav")) {
        char lat[32], lon[32];
        dest_t *d = calloc(1, sizeof *d);
        param(query, "q", d->query, sizeof d->query);
        param(query, "name", d->name, sizeof d->name);
        if (param(query, "lat", lat, sizeof lat) && param(query, "lon", lon, sizeof lon)) {
            d->have_ll = 1; d->lat = atof(lat); d->lon = atof(lon);
        }
        if (!d->have_ll && !d->query[0]) {
            free(d);
            reply(c, 400, "text/plain", "Give q=ADDRESS or lat=..&lon=..\n");
        } else {
            char msg[400];
            if (d->have_ll) snprintf(msg, sizeof msg, "Sent to the car: %.5f, %.5f %s\n", d->lat, d->lon, d->name);
            else snprintf(msg, sizeof msg, "Sent to the car: %s\n", d->query);
            PostMessageW(g_notify, WM_APP_DEST, 0, (LPARAM) d);
            reply(c, 200, "text/plain", msg);
        }
    } else reply(c, 404, "text/plain", "Not found\n");
}

static DWORD WINAPI server(LPVOID arg)
{
    SOCKET l = socket(AF_INET, SOCK_STREAM, 0);
    struct sockaddr_in sa;
    (void) arg;
    memset(&sa, 0, sizeof sa);
    sa.sin_family = AF_INET; sa.sin_port = htons((u_short) cfg.http_port); sa.sin_addr.s_addr = htonl(INADDR_ANY);
    if (bind(l, (struct sockaddr *) &sa, sizeof sa) != 0 || listen(l, 4) != 0) {
        nlog("http: cannot listen on port %d (%d)", cfg.http_port, WSAGetLastError());
        return 1;
    }
    nlog("http: listening on port %d", cfg.http_port);
    for (;;) {
        SOCKET c = accept(l, NULL, NULL);
        if (c == INVALID_SOCKET) { Sleep(500); continue; }
        handle(c);
        shutdown(c, SD_SEND);
        Sleep(50);
        closesocket(c);
    }
}

void httpd_init(HWND notify)
{
    g_notify = notify;
    if (cfg.http_port > 0) CloseHandle(CreateThread(NULL, 0, server, NULL, 0, NULL));
}
