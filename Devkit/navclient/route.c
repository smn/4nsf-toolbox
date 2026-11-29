/* route.c: parse an OSRM / Mapbox Directions v5 route and match positions to it. */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "navcore.h"

#define PI 3.14159265358979323846
#define M_PER_DEG 111320.0

void world_from_ll(double lat, double lon, uint32_t *wx, uint32_t *wy)
{
    double scale = (double) (1u << WORLD_BITS);
    double x = (lon + 180.0) / 360.0;
    double r = lat * PI / 180.0;
    double y = (1.0 - log(tan(r) + 1.0 / cos(r)) / PI) / 2.0;
    if (x < 0) x = 0;
    if (x > 0.999999999) x = 0.999999999;
    if (y < 0) y = 0;
    if (y > 0.999999999) y = 0.999999999;
    *wx = (uint32_t) (x * scale);
    *wy = (uint32_t) (y * scale);
}

void ll_from_world(uint32_t wx, uint32_t wy, double *lat, double *lon)
{
    double scale = (double) (1u << WORLD_BITS);
    double n = PI * (1.0 - 2.0 * wy / scale);
    *lon = wx / scale * 360.0 - 180.0;
    *lat = atan(sinh(n)) * 180.0 / PI;
}

double dist_m(double lat1, double lon1, double lat2, double lon2)
{
    double dy = (lat2 - lat1) * M_PER_DEG;
    double dx = (lon2 - lon1) * M_PER_DEG * cos((lat1 + lat2) * PI / 360.0);
    return sqrt(dx * dx + dy * dy);
}

static int polyline_count(const char *s)
{
    int n = 0;
    for (; *s; s++)
        if (((*s - 63) & 0x20) == 0) n++;
    return n / 2;
}

static void polyline_decode(const char *s, double factor, double *lat, double *lon, int max, int *count)
{
    long la = 0, lo = 0;
    int n = 0;
    while (*s && n < max) {
        for (int which = 0; which < 2; which++) {
            long result = 0;
            int shift = 0, b;
            do {
                if (!*s) { *count = n; return; }
                b = *s++ - 63;
                result |= (long) (b & 0x1f) << shift;
                shift += 5;
            } while (b >= 0x20);
            long d = (result & 1) ? ~(result >> 1) : (result >> 1);
            if (which == 0) la += d; else lo += d;
        }
        lat[n] = la / factor; lon[n] = lo / factor;
        n++;
    }
    *count = n;
}

static const struct { const char *s; int v; } k_types[] = {
    { "depart", M_DEPART }, { "turn", M_TURN }, { "continue", M_CONTINUE }, { "new name", M_NEWNAME },
    { "fork", M_FORK }, { "on ramp", M_ONRAMP }, { "off ramp", M_OFFRAMP }, { "merge", M_MERGE },
    { "roundabout", M_ROUNDABOUT }, { "rotary", M_ROUNDABOUT }, { "roundabout turn", M_TURN },
    { "exit roundabout", M_EXIT_ROUNDABOUT }, { "exit rotary", M_EXIT_ROUNDABOUT },
    { "end of road", M_ENDOFROAD }, { "arrive", M_ARRIVE }, { NULL, M_OTHER } };
static const struct { const char *s; int v; } k_mods[] = {
    { "uturn", D_UTURN }, { "sharp left", D_SHARP_LEFT }, { "left", D_LEFT }, { "slight left", D_SLIGHT_LEFT },
    { "straight", D_STRAIGHT }, { "slight right", D_SLIGHT_RIGHT }, { "right", D_RIGHT },
    { "sharp right", D_SHARP_RIGHT }, { "none", D_NONE }, { NULL, D_NONE } };

static int lookup_type(const char *s)
{
    int i;
    for (i = 0; k_types[i].s; i++)
        if (!strcmp(k_types[i].s, s)) break;
    return k_types[i].v;
}

static int lookup_mod(const char *s)
{
    int i;
    for (i = 0; k_mods[i].s; i++)
        if (!strcmp(k_mods[i].s, s)) break;
    return k_mods[i].v;
}

static void copy(char *dst, int n, const char *src)
{
    if (!src) src = "";
    strncpy(dst, src, n - 1);
    dst[n - 1] = 0;
}

route_t *route_parse(char *json, int precision, char *err, int errlen)
{
    jarena *arena;
    jv *root = json_parse(json, &arena);
    route_t *r = NULL;
    if (errlen) err[0] = 0;
    if (!root) { snprintf(err, errlen, "malformed answer from the routing service"); return NULL; }
    const char *code = j_str(j_get(root, "code"), "");
    jv *route = j_idx(j_get(root, "routes"), 0);
    if (strcmp(code, "Ok") != 0 || !route) {
        snprintf(err, errlen, "%s", j_str(j_get(root, "message"), code[0] ? code : "no route"));
        goto out;
    }
    r = calloc(1, sizeof *r);
    if (!r) goto out;

    jv *geom = j_get(route, "geometry");
    int n = 0;
    if (geom && geom->type == J_STR) {
        int max = polyline_count(geom->u.str) + 1;
        r->lat = malloc(max * sizeof(double)); r->lon = malloc(max * sizeof(double));
        if (!r->lat || !r->lon) goto fail;
        polyline_decode(geom->u.str, precision == 5 ? 1e5 : 1e6, r->lat, r->lon, max, &n);
    } else if (geom && geom->type == J_OBJ) {           /* geometries=geojson */
        jv *co = j_get(geom, "coordinates");
        int max = j_len(co);
        r->lat = malloc((max + 1) * sizeof(double)); r->lon = malloc((max + 1) * sizeof(double));
        if (!r->lat || !r->lon) goto fail;
        for (jv *c = co ? co->u.child : NULL; c; c = c->next, n++) {
            r->lon[n] = j_num(j_idx(c, 0), 0); r->lat[n] = j_num(j_idx(c, 1), 0);
        }
    }
    if (n < 2) { snprintf(err, errlen, "route has no geometry"); goto fail; }
    r->npts = n;
    r->wx = malloc(n * sizeof(uint32_t)); r->wy = malloc(n * sizeof(uint32_t)); r->cum = malloc(n * sizeof(float));
    if (!r->wx || !r->wy || !r->cum) goto fail;
    {
        double acc = 0;
        for (int i = 0; i < n; i++) {
            world_from_ll(r->lat[i], r->lon[i], &r->wx[i], &r->wy[i]);
            if (i) acc += dist_m(r->lat[i - 1], r->lon[i - 1], r->lat[i], r->lon[i]);
            r->cum[i] = (float) acc;
        }
    }
    r->dist = (float) j_num(j_get(route, "distance"), r->cum[n - 1]);
    r->dur = (float) j_num(j_get(route, "duration"), 0);

    int nsteps = 0;
    jv *legs = j_get(route, "legs");
    for (jv *leg = legs ? legs->u.child : NULL; leg; leg = leg->next)
        nsteps += j_len(j_get(leg, "steps"));
    r->steps = calloc(nsteps + 1, sizeof(step_t));
    if (!r->steps) goto fail;
    /* the service's distances and ours differ slightly; scale step offsets onto the geometry */
    double scale = r->dist > 1 ? r->cum[n - 1] / r->dist : 1.0;
    double at = 0;
    int pt = 0;
    for (jv *leg = legs ? legs->u.child : NULL; leg; leg = leg->next) {
        jv *steps = j_get(leg, "steps");
        for (jv *st = steps ? steps->u.child : NULL; st; st = st->next) {
            step_t *s = &r->steps[r->nsteps++];
            jv *man = j_get(st, "maneuver");
            s->type = (uint8_t) lookup_type(j_str(j_get(man, "type"), ""));
            s->mod = (uint8_t) lookup_mod(j_str(j_get(man, "modifier"), "none"));
            s->exit = (uint8_t) j_num(j_get(man, "exit"), 0);
            {
                int before = (int) j_num(j_get(man, "bearing_before"), 0), after = (int) j_num(j_get(man, "bearing_after"), 0);
                if (s->type == M_ROUNDABOUT && st->next)        /* leave direction: from the step that exits it */
                    after = (int) j_num(j_get(j_get(st->next, "maneuver"), "bearing_after"), after);
                int d = ((after - before) % 360 + 540) % 360 - 180;
                s->angle = (int16_t) d;
            }
            if (s->type == M_ARRIVE && (leg->next || st->next)) s->type = M_OTHER;   /* intermediate waypoint */
            copy(s->name, sizeof s->name, j_str(j_get(st, "name"), ""));
            copy(s->ref, sizeof s->ref, j_str(j_get(st, "ref"), ""));
            copy(s->dest, sizeof s->dest, j_str(j_get(st, "destinations"), ""));
            s->len = (float) (j_num(j_get(st, "distance"), 0) * scale);
            s->dur = (float) j_num(j_get(st, "duration"), 0);
            s->at = (float) at;
            /* vertex of the manoeuvre: by distance, then the nearest vertex to its location nearby */
            while (pt < n - 1 && r->cum[pt] < at - 0.5) pt++;
            {
                jv *loc = j_get(man, "location");
                double mlon = j_num(j_idx(loc, 0), r->lon[pt]), mlat = j_num(j_idx(loc, 1), r->lat[pt]);
                int best = pt;
                double bd = 1e30;
                for (int k = pt - 6; k <= pt + 6; k++) {
                    if (k < 0 || k >= n) continue;
                    double d = dist_m(mlat, mlon, r->lat[k], r->lon[k]);
                    if (d < bd) { bd = d; best = k; }
                }
                if (bd < 30) { s->pt = best; s->at = r->cum[best]; }
                else s->pt = pt;
            }
            /* lanes approaching the manoeuvre */
            jv *lanes = j_get(j_idx(j_get(st, "intersections"), 0), "lanes");
            for (jv *l = lanes ? lanes->u.child : NULL; l && s->nlanes < 8; l = l->next) {
                uint16_t m = 0;
                jv *ind = j_get(l, "indications");
                for (jv *i = ind ? ind->u.child : NULL; i; i = i->next)
                    m |= (uint16_t) (1u << lookup_mod(j_str(i, "none")));
                jv *valid = j_get(l, "valid");
                if (valid && valid->type == J_BOOL && valid->u.b) m |= LANE_VALID;
                s->lanes[s->nlanes++] = m;
            }
            at += s->len;
        }
    }
    if (r->nsteps == 0) { snprintf(err, errlen, "route has no steps (steps=true missing?)"); goto fail; }
    /* fix lengths after snapping manoeuvres to vertices */
    for (int i = 0; i < r->nsteps; i++)
        r->steps[i].len = (i + 1 < r->nsteps ? r->steps[i + 1].at : r->cum[n - 1]) - r->steps[i].at;
    r->dist = r->cum[n - 1];
    goto out;
fail:
    route_free(r);
    r = NULL;
    if (errlen && !err[0]) snprintf(err, errlen, "out of memory");
out:
    json_free(arena);
    return r;
}

void route_free(route_t *r)
{
    if (!r) return;
    free(r->lat); free(r->lon); free(r->wx); free(r->wy); free(r->cum); free(r->steps);
    free(r);
}

/* distance from p to segment a-b in metres (planar), t = position along it 0..1 */
static double seg_dist(const route_t *r, int i, double lat, double lon, double coslat, double *t)
{
    double ax = (r->lon[i] - lon) * coslat * M_PER_DEG, ay = (r->lat[i] - lat) * M_PER_DEG;
    double bx = (r->lon[i + 1] - lon) * coslat * M_PER_DEG, by = (r->lat[i + 1] - lat) * M_PER_DEG;
    double dx = bx - ax, dy = by - ay, l2 = dx * dx + dy * dy, u = 0;
    if (l2 > 1e-9) {
        u = -(ax * dx + ay * dy) / l2;
        if (u < 0) u = 0;
        if (u > 1) u = 1;
    }
    double px = ax + u * dx, py = ay + u * dy;
    *t = u;
    return sqrt(px * px + py * py);
}

static void search(const route_t *r, double lat, double lon, int from, int to, int *best, double *bd, double *bt)
{
    double coslat = cos(lat * PI / 180.0);
    if (from < 0) from = 0;
    if (to > r->npts - 2) to = r->npts - 2;
    for (int i = from; i <= to; i++) {
        double t, d = seg_dist(r, i, lat, lon, coslat, &t);
        if (d < *bd) { *bd = d; *best = i; *bt = t; }
    }
}

void route_snap(const route_t *r, double lat, double lon, snap_t *s)
{
    int best = -1;
    double bd = 1e30, bt = 0;
    if (s->seg >= 0)
        search(r, lat, lon, s->seg - 3, s->seg + 60, &best, &bd, &bt);
    if (best < 0 || bd > 40.0) {                /* lost: look at the whole route */
        int b2 = -1;
        double d2 = 1e30, t2 = 0;
        search(r, lat, lon, 0, r->npts - 2, &b2, &d2, &t2);
        if (b2 >= 0 && d2 < bd - 15.0) { best = b2; bd = d2; bt = t2; }
        else if (best < 0) { best = b2; bd = d2; bt = t2; }
    }
    s->seg = best;
    s->lateral = (float) bd;
    s->progress = r->cum[best] + (float) (bt * (r->cum[best + 1] - r->cum[best]));
    {
        double coslat = cos(lat * PI / 180.0);
        double dx = (r->lon[best + 1] - r->lon[best]) * coslat, dy = r->lat[best + 1] - r->lat[best];
        double b = atan2(dx, dy) * 180.0 / PI;
        s->bearing = (float) (b < 0 ? b + 360.0 : b);
    }
}

/* Sun below about -4 degrees: headlights time. NOAA's short formulas. */
int sun_is_down(double lat, double lon, int year, int month, int day, int hour, int minute)
{
    static const int cum[12] = { 0, 31, 59, 90, 120, 151, 181, 212, 243, 273, 304, 334 };
    int doy = cum[(month - 1) % 12] + day + ((month > 2 && year % 4 == 0) ? 1 : 0);
    double g = 2.0 * PI / 365.0 * (doy - 1 + (hour - 12) / 24.0);
    double eq = 229.18 * (0.000075 + 0.001868 * cos(g) - 0.032077 * sin(g) - 0.014615 * cos(2 * g) - 0.040849 * sin(2 * g));
    double decl = 0.006918 - 0.399912 * cos(g) + 0.070257 * sin(g) - 0.006758 * cos(2 * g) + 0.000907 * sin(2 * g)
                  - 0.002697 * cos(3 * g) + 0.00148 * sin(3 * g);
    double tst = hour * 60.0 + minute + eq + 4.0 * lon;                 /* true solar time, minutes */
    double ha = (tst / 4.0 - 180.0) * PI / 180.0, la = lat * PI / 180.0;
    double cosz = sin(la) * sin(decl) + cos(la) * cos(decl) * cos(ha);
    return cosz < -0.07;                                                /* zenith beyond 94 degrees */
}
