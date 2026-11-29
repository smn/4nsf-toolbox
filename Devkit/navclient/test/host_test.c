/* Host test for the portable core: parse a saved OSRM answer, drive along it
 * and print what the guidance says and when.
 *   host_test route.json [deviate_at_km]                                     */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../navcore.h"

int main(int argc, char **argv)
{
    FILE *f = fopen(argc > 1 ? argv[1] : "route.json", "rb");
    if (!f) { perror("route"); return 2; }
    fseek(f, 0, SEEK_END); long n = ftell(f); fseek(f, 0, SEEK_SET);
    char *buf = malloc(n + 1);
    if (fread(buf, 1, n, f) != (size_t) n) return 2;
    buf[n] = 0; fclose(f);
    char err[128];
    route_t *r = route_parse(buf, 6, err, sizeof err);
    if (!r) { printf("parse failed: %s\n", err); return 1; }
    printf("route: %d points, %d steps, %.1f km, %.0f min\n", r->npts, r->nsteps, r->dist / 1000, r->dur / 60);
    for (int i = 0; i < r->nsteps; i++) {
        char t[160]; step_text(&r->steps[i], t, sizeof t);
        printf("  step %2d at %8.0f m len %7.0f %s%s  [%s] lanes=%d\n", i, r->steps[i].at, r->steps[i].len,
               step_spoken(&r->steps[i]) ? "*" : " ", t, r->steps[i].name, r->steps[i].nlanes);
    }
    /* round trip of the projection */
    { uint32_t x, y; double la, lo; world_from_ll(r->lat[0], r->lon[0], &x, &y); ll_from_world(x, y, &la, &lo);
      printf("projection round trip error: %.7f %.7f deg\n", la - r->lat[0], lo - r->lon[0]); }

    double deviate = argc > 2 ? atof(argv[2]) * 1000.0 : -1;
    guide_t g; guide_start(&g, r);
    double pos = 0;             /* metres along the route */
    int seg = 0, spoken = 0, t = 0;
    while (pos < r->dist + 20) {
        /* speed: 50 km/h on short steps, 120 on long ones, slower near manoeuvres */
        const step_t *cur = &r->steps[g.step];
        float v = cur->len > 3000 ? 33.0f : cur->len > 800 ? 22.0f : 12.0f;
        if (g.to_next < 80) v = 8.0f;
        while (seg < r->npts - 2 && r->cum[seg + 1] < pos) seg++;
        double fr = (pos - r->cum[seg]) / (r->cum[seg + 1] - r->cum[seg] + 1e-9);
        if (fr > 1) fr = 1;
        double lat = r->lat[seg] + (r->lat[seg + 1] - r->lat[seg]) * fr;
        double lon = r->lon[seg] + (r->lon[seg + 1] - r->lon[seg]) * fr;
        if (deviate >= 0 && pos > deviate) lat += (pos - deviate) * 0.3 / 111320.0;   /* drift north */
        utter_t u;
        int fl = guide_update(&g, lat, lon, v, &u);
        if (fl & G_SPEAK) {
            char txt[160] = "";
            if (g.next >= 0) step_text(&r->steps[g.next], txt, sizeof txt);
            printf("t=%5ds km %7.2f to_next %6.0f m v=%3.0f km/h  SAY: %-58s | %s\n", t, pos / 1000, g.to_next, v * 3.6, u.text, txt);
            spoken++;
        }
        if (fl & G_OFFROUTE) { printf("t=%5ds km %7.2f OFF ROUTE (lateral %.0f m) -> reroute\n", t, pos / 1000, g.snap.lateral); break; }
        if (fl & G_ARRIVED) { printf("arrived, remaining %.0f m, %.0f s\n", g.remain_m, g.remain_s); break; }
        pos += v; t++;
    }
    printf("%d announcements in %d s; remaining at end %.0f m\n", spoken, t, g.remain_m);
    guide_stop(&g);
    route_free(r);
    free(buf);
    return 0;
}
