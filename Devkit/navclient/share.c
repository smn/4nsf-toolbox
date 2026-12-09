/*
 * share.c: find the destination in what a phone shares: a link from Apple
 * Maps or Google Maps, a geo: address, a pair of coordinates or plain text.
 * No network and no Windows here, so the host test can run it.
 *
 *   https://maps.apple.com/?address=..&ll=52.5163,13.3777&q=Brandenburg+Gate
 *   https://maps.apple.com/place?coordinate=52.5163,13.3777&name=..
 *   Name https://maps.apple.com/directions?destination=Street+1,+Berlin&source=..
 *   https://www.google.com/maps/place/Name/@52.51,13.37,17z/data=..!3d52.5163!4d13.3777..
 *   https://maps.google.com/?q=Name,+Street+1,+Berlin&ftid=0x..
 *   https://www.google.com/maps/search/?api=1&query=..
 *   geo:52.5163,13.3777?q=..
 *   https://maps.app.goo.gl/AbCd, https://maps.apple/p/AbCd    short: follow them first
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "navcore.h"

static void put(char *dst, int n, const char *src, size_t len)
{
    if (n <= 0) return;
    if (len >= (size_t) n) len = (size_t) n - 1;
    memcpy(dst, src, len);
    dst[len] = 0;
}

/* %xx and + in place; then line ends to spaces and the ends trimmed */
static void tidy(char *s, int decode)
{
    char *o = s, *p = s;
    for (; *p; p++) {
        if (decode && *p == '+') *o++ = ' ';
        else if (decode && *p == '%' && p[1] && p[2]) {
            char h[3] = { p[1], p[2], 0 };
            *o++ = (char) strtol(h, NULL, 16);
            p += 2;
        } else *o++ = *p;
    }
    *o = 0;
    for (p = s; *p; p++) if (*p == '\n' || *p == '\r' || *p == '\t') *p = ' ';
    while (o > s && o[-1] == ' ') *--o = 0;
    for (p = s; *p == ' '; p++) ;
    if (p != s) memmove(s, p, strlen(p) + 1);
}

/* "52.5163,13.3777" (a space or %2C may separate): 1 when both are plausible */
static int latlon(const char *s, double *lat, double *lon)
{
    char *e;
    double a, b;
    while (*s == ' ') s++;
    a = strtod(s, &e);
    if (e == s) return 0;
    if (!strncmp(e, "%2C", 3) || !strncmp(e, "%2c", 3)) e += 3;
    else if (*e == ',') e++;
    else return 0;
    while (*e == ' ' || *e == '+') e++;
    s = e;
    b = strtod(s, &e);
    if (e == s || a < -90 || a > 90 || b < -180 || b > 180 || (a == 0 && b == 0)) return 0;
    *lat = a; *lon = b;
    return 1;
}

/* the value of key in "a=1&b=2", still encoded; NULL when absent */
static const char *qparam(const char *query, const char *key, size_t *len)
{
    size_t kl = strlen(key);
    for (const char *p = query; p && *p; ) {
        const char *e = p + strcspn(p, "&#");
        if (!strncmp(p, key, kl) && p[kl] == '=') { *len = (size_t) (e - p) - kl - 1; return p + kl + 1; }
        if (*e != '&') break;
        p = e + 1;
    }
    return NULL;
}

static int host_is(const char *host, size_t hl, const char *name)
{
    size_t nl = strlen(name);
    return hl >= nl && !strncmp(host + hl - nl, name, nl) && (hl == nl || host[hl - nl - 1] == '.');
}

/* coordinates when a parameter holds them, else its text as the search */
static int from_param(const char *query, const char *key, double *lat, double *lon, char *text, int nt)
{
    size_t l;
    const char *v = qparam(query, key, &l);
    char tmp[300];
    if (!v || !l) return 0;
    put(tmp, sizeof tmp, v, l);
    if (latlon(tmp, lat, lon)) return 1;
    tidy(tmp, 1);
    if (!tmp[0]) return 0;
    put(text, nt, tmp, strlen(tmp));
    return 2;
}

/* What was shared, as a point (with a name) or as a text to search for.
 * Returns SHARE_NONE, SHARE_POINT, SHARE_TEXT, or SHARE_FOLLOW with the short
 * link in query: ask for it and parse the address it redirects to. */
int share_parse(const char *in, double *lat, double *lon, char *name, int nn, char *query, int nq)
{
    const char *u = strstr(in, "https://"), *host, *path, *q;
    size_t hl, l;
    name[0] = query[0] = 0;
    if (!u) u = strstr(in, "http://");
    if (!u) {
        const char *g = strstr(in, "geo:");
        if (g && latlon(g + 4, lat, lon)) {
            const char *qm = strchr(g, '?');
            if (qm && from_param(qm + 1, "q", lat, lon, name, nn) == 1) name[0] = 0;
            return SHARE_POINT;
        }
        if (latlon(in, lat, lon)) return SHARE_POINT;
        put(query, nq, in, strlen(in));
        tidy(query, 0);
        return query[0] ? SHARE_TEXT : SHARE_NONE;
    }
    /* a name before the link, as some apps share it */
    if (u > in) { put(name, nn, in, (size_t) (u - in)); tidy(name, 0); }
    host = strstr(u, "://") + 3;
    hl = strcspn(host, "/?# \r\n");
    path = host + hl;
    l = strcspn(path, " \r\n");                 /* the link ends at white space */
    {
        char url[2048];
        char *p;
        put(url, sizeof url, u, (size_t) (path - u) + l);
        p = url + (path - u);
        host = url + (host - u); path = p;
        q = strchr(path, '?');
        q = q ? q + 1 : "";

        if (host_is(host, hl, "goo.gl") || host_is(host, hl, "g.co") || host_is(host, hl, "maps.apple")) {
            put(query, nq, url, strlen(url));
            return SHARE_FOLLOW;
        }
        if (host_is(host, hl, "apple.com")) {
            int have = 0;
            size_t vl;
            const char *v;
            if ((v = qparam(q, "ll", &vl)) || (v = qparam(q, "coordinate", &vl))) have = latlon(v, lat, lon);
            {   /* the label: name, else q when that is not a pair of coordinates */
                double a, b;
                if (from_param(q, "name", &a, &b, name, nn) != 2) from_param(q, "q", &a, &b, name, nn);
            }
            if (have) return SHARE_POINT;
            /* a place shared from the app: directions?destination=ADDRESS&source=where the phone is */
            switch (from_param(q, "destination", lat, lon, query, nq)) { case 1: return SHARE_POINT; case 2: return SHARE_TEXT; }
            switch (from_param(q, "daddr", lat, lon, query, nq)) { case 1: return SHARE_POINT; case 2: return SHARE_TEXT; }
            if (from_param(q, "address", lat, lon, query, nq) == 2) return SHARE_TEXT;
            switch (from_param(q, "q", lat, lon, query, nq)) { case 1: return SHARE_POINT; case 2: return SHARE_TEXT; }
            if ((v = qparam(q, "sll", &vl)) && latlon(v, lat, lon)) return SHARE_POINT;
            return SHARE_NONE;
        }
        if (strstr(host, "google.") && host + hl > strstr(host, "google.")) {
            static const char *const keys[] = { "q", "query", "destination", "daddr" };
            char seg[200] = "";
            const char *pl = strstr(path, "/place/"), *d3 = strstr(path, "!3d"), *at;
            {   /* the cookie consent page, when a phone followed a short link: the real link is in continue= */
                size_t cl;
                const char *cv = qparam(q, "continue", &cl);
                if (cv && cl > 8 && cl < sizeof url) {
                    char inner[2048], keep[96];
                    put(inner, sizeof inner, cv, cl);
                    tidy(inner, 1);
                    put(keep, sizeof keep, name, strlen(name));
                    if (strstr(inner, "://") && !strstr(inner, "continue=")) {
                        int k = share_parse(inner, lat, lon, name, nn, query, nq);
                        if (!name[0]) put(name, nn, keep, strlen(keep));
                        return k;
                    }
                }
            }
            if (!pl && (pl = strstr(path, "/search/")) != NULL) pl += 1;        /* same length as "/place/" + 1 */
            if (pl) {
                pl += 7;
                put(seg, sizeof seg, pl, strcspn(pl, "/?"));
                tidy(seg, 1);
            } else if ((pl = strstr(path, "/dir/")) != NULL) {
                /* directions: the last place before the view or the data */
                const char *s = pl + 5, *last = s;
                while (*s && *s != '?' && *s != '@' && strncmp(s, "data=", 5)) { if (*s == '/' && s[1] && s[1] != '@' && strncmp(s + 1, "data=", 5)) last = s + 1; s++; }
                put(seg, sizeof seg, last, strcspn(last, "/?"));
                tidy(seg, 1);
            }
            /* the place itself: !3d<lat>!4d<lon> in the data; the @ pair is only the middle of the view */
            if (d3) {
                const char *d4 = strstr(d3, "!4d");
                char *e;
                double a = strtod(d3 + 3, &e), b = d4 ? strtod(d4 + 3, NULL) : 0;
                if (d4 && e != d3 + 3 && a >= -90 && a <= 90 && b >= -180 && b <= 180) {
                    *lat = a; *lon = b;
                    if (seg[0]) put(name, nn, seg, strlen(seg));
                    return SHARE_POINT;
                }
            }
            if (seg[0] && latlon(seg, lat, lon)) return SHARE_POINT;
            for (unsigned i = 0; i < sizeof keys / sizeof keys[0]; i++)
                switch (from_param(q, keys[i], lat, lon, query, nq)) { case 1: return SHARE_POINT; case 2: return SHARE_TEXT; }
            if (seg[0]) { put(query, nq, seg, strlen(seg)); return SHARE_TEXT; }
            if ((at = strchr(path, '@')) != NULL && latlon(at + 1, lat, lon)) return SHARE_POINT;
            return SHARE_NONE;
        }
        /* any other link: coordinates or a place in the usual parameters */
        {
            size_t vl;
            const char *v;
            if (((v = qparam(q, "ll", &vl)) || (v = qparam(q, "mlat", &vl))) && latlon(v, lat, lon)) return SHARE_POINT;
            switch (from_param(q, "q", lat, lon, query, nq)) { case 1: return SHARE_POINT; case 2: return SHARE_TEXT; }
        }
    }
    return SHARE_NONE;
}
