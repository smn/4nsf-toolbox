/*
 * traffic.c: jams, incidents and closures from a public traffic feed, to warn
 * about the ones that lie on the route.
 *
 * The feed is the one behind Rijkswaterstaat's traffic site (national roads
 * of the Netherlands): one JSON document with every current obstruction,
 * each a road number, a direction and a place as text, one coordinate, a
 * delay in minutes and a length in metres. It is fetched when guidance
 * starts and every ten minutes while it lasts; about 30 KB each time.
 *
 * The router knows nothing of this: the warning informs the driver, it does
 * not change the route.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "nav.h"

#define REFRESH_MS (10 * 60 * 1000)

volatile LONG traffic_active;           /* set by the window while guidance runs */

static CRITICAL_SECTION g_lock;
static HANDLE g_wake;
static HWND g_notify;
static jam_t g_all[160];
static int g_nall;
static DWORD g_fetched;                 /* tick of the last good fetch, 0 = never */

/* what the feed calls an obstruction, in the words of the rest of the program */
static const char *english(const char *title, int type)
{
    static const char *const map[][2] = {
        { "Langzaam rijdend verkeer", "slow traffic" }, { "Stilstaand verkeer", "stationary traffic" },
        { "Langzaam rijdend tot stilstaand verkeer", "slow to stationary traffic" },
        { "Rijbaan afgesloten", "road closed" }, { "Parallelrijbaan afgesloten", "parallel road closed" },
        { "Toerit afgesloten", "slip road closed" }, { "Afrit afgesloten", "exit closed" },
        { "Verbindingsweg afgesloten", "link road closed" }, { "Ongeval", "accident" },
        { "Voertuig obstructie", "broken-down vehicle" }, { "Defecte vrachtwagen", "broken-down lorry" },
        { "Defect voertuig", "broken-down vehicle" }, { "Verkeersbeperkingen", "restrictions" },
    };
    for (unsigned i = 0; i < sizeof map / sizeof map[0]; i++)
        if (!strcmp(title, map[i][0])) return map[i][1];
    return title[0] ? title : type == 4 ? "traffic jam" : "obstruction";
}

static void fetch(void)
{
    http_resp_t r;
    jarena *arena;
    jv *root, *list;
    static jam_t found[160];
    int n = 0;
    DWORD t0 = GetTickCount();
    if (http_get(cfg.traffic_url, &r) != 0) { nlog("traffic: no answer"); return; }
    if (r.status != 200 || !r.body) { nlog("traffic: the service answered %d", r.status); free(r.body); return; }
    root = json_parse(r.body, &arena);
    list = root ? j_get(root, "obstructions") : NULL;
    if (!list) { nlog("traffic: answer not understood"); if (root) json_free(arena); free(r.body); return; }
    for (jv *e = list->u.child; e && n < 160; e = e->next) {
        jam_t *j = &found[n];
        int type = (int) j_num(j_get(e, "obstructionType"), -1);
        const char *title = j_str(j_get(e, "title"), "");
        jv *cur = j_get(e, "isCurrent");
        if (cur && cur->type == J_BOOL && !cur->u.b) continue;
        /* jams, incidents and closures; planned roadworks (1) and speed limits (19) are left out */
        if (type != 4 && type != 5 && !(type == 7 && strstr(title, "afgesloten"))) continue;
        memset(j, 0, sizeof *j);
        j->type = type;
        j->lat = j_num(j_get(e, "latitude"), 0); j->lon = j_num(j_get(e, "longitude"), 0);
        if (j->lat == 0 && j->lon == 0) continue;
        j->delay_min = (int) (j_num(j_get(e, "delay"), 0) + 0.5);
        j->length_m = (int) j_num(j_get(e, "length"), 0);
        strncpy(j->road, j_str(j_get(e, "roadNumber"), ""), sizeof j->road - 1);
        strncpy(j->what, english(title, type), sizeof j->what - 1);
        snprintf(j->where, sizeof j->where, "%s. %s", j_str(j_get(e, "directionText"), ""), j_str(j_get(e, "locationText"), ""));
        j->progress = -1;
        n++;
    }
    nlog("traffic: %d obstructions that matter out of %d, %d bytes in %lu ms", n, j_len(list), r.len, GetTickCount() - t0);
    json_free(arena);
    free(r.body);
    EnterCriticalSection(&g_lock);
    memcpy(g_all, found, (size_t) n * sizeof found[0]);
    g_nall = n;
    g_fetched = GetTickCount() | 1;
    LeaveCriticalSection(&g_lock);
    PostMessageW(g_notify, WM_APP_TRAFFIC, 0, 0);
}

static DWORD WINAPI worker(LPVOID arg)
{
    (void) arg;
    for (;;) {
        WaitForSingleObject(g_wake, 15000);
        if (!traffic_active || !cfg.traffic_url[0]) continue;
        if (g_fetched && GetTickCount() - g_fetched < REFRESH_MS) continue;
        if (net_urgent > 0) continue;               /* a route or a search goes first */
        fetch();
        if (!g_fetched) Sleep(45000);               /* nothing yet: not every 15 s on a dead link */
    }
    return 0;
}

void traffic_init(HWND notify)
{
    g_notify = notify;
    InitializeCriticalSection(&g_lock);
    g_wake = CreateEventW(NULL, FALSE, FALSE, NULL);
    CloseHandle(CreateThread(NULL, 0, worker, NULL, 0, NULL));
}

/* guidance started: look now if what we have is older than two minutes */
void traffic_refresh(void)
{
    if (g_fetched && GetTickCount() - g_fetched > 120000) g_fetched = 0;
    SetEvent(g_wake);
}

/* is the road number one of those in a step's ref ("A12; E35")? */
static int on_road(const char *ref, const char *road)
{
    size_t n = strlen(road);
    for (const char *p = ref; (p = strstr(p, road)) != NULL; p += n) {
        int before = p == ref || p[-1] == ' ' || p[-1] == ';' || p[-1] == ',';
        int after = p[n] == 0 || p[n] == ' ' || p[n] == ';' || p[n] == ',';
        if (before && after) return 1;
    }
    return 0;
}

/* The obstructions that lie on the route, sorted by distance along it.
 * An obstruction counts when its coordinate is within 12 m of the route
 * line. The feed puts the coordinate on the carriageway concerned: measured
 * against routes driven past four obstructions, it lay 0 to 1 m from the
 * route in the right direction and 18 to 150 m from the one coming back.
 * The coordinate is the head of the queue (the far end: in four entries of
 * the form "between X and Y" it lay at Y), which then reaches back along the
 * route by the reported length. A queue whose head lies past the point where
 * the route leaves the road is not found at all: the feed has no geometry. */
int traffic_on_route(const route_t *r, jam_t *out, int max)
{
    int n = 0;
    if (!r) return 0;
    EnterCriticalSection(&g_lock);
    for (int i = 0; i < g_nall; i++) {
        snap_t s;
        jam_t j = g_all[i];
        int k;
        memset(&s, 0, sizeof s);
        s.seg = -1;
        route_snap(r, j.lat, j.lon, &s);
        if (s.seg < 0 || s.lateral > 12.0f) continue;
        j.progress = s.progress;
        j.from = s.progress - (j.length_m > 0 ? j.length_m : 0);
        if (j.from < 0) j.from = 0;
        /* a queue on the A12 does not reach back onto the street that leads
         * to it: keep the stretch on the steps of the route that carry the
         * obstruction's road number */
        if (j.road[0] && r->nsteps > 0) {
            int st = 0;
            while (st + 1 < r->nsteps && r->steps[st + 1].at <= j.progress) st++;
            if (on_road(r->steps[st].ref, j.road)) {
                while (st > 0 && r->steps[st].at > j.from && on_road(r->steps[st - 1].ref, j.road)) st--;
                if (r->steps[st].at > j.from) j.from = r->steps[st].at;
            }
        }
        /* the delay is that of the whole queue: count the share of it that
         * the route goes through */
        if (j.length_m > 0 && j.delay_min > 0 && j.progress - j.from < j.length_m) {
            j.delay_min = (int) (j.delay_min * (j.progress - j.from) / j.length_m + 0.5f);
            if (j.delay_min < 1) j.delay_min = 1;
        }
        for (k = n; k > 0 && out[k - 1].progress > j.progress; k--)
            if (k < max) out[k] = out[k - 1];
        if (k < max) out[k] = j;
        if (n < max) n++;
    }
    LeaveCriticalSection(&g_lock);
    return n;
}
