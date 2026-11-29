/* guide.c: turn-by-turn logic: which manoeuvre is next, when to announce it,
 * when the car has left the route. Portable; fed one GPS fix per call. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "navcore.h"

/* The voice set. mkvoice.sh renders one clip per row; other languages only
 * need this table translated (word order stays "in <distance> <manoeuvre>"). */
const char *const voice_clips[][2] = {
    { "in", "In" }, { "now", "Now" }, { "then", "then" },
    { "d50", "50 metres" }, { "d100", "100 metres" }, { "d200", "200 metres" }, { "d300", "300 metres" },
    { "d400", "400 metres" }, { "d500", "500 metres" }, { "d800", "800 metres" },
    { "d1000", "1 kilometre" }, { "d2000", "2 kilometres" }, { "d3000", "3 kilometres" },
    { "turn_left", "turn left" }, { "turn_right", "turn right" },
    { "slight_left", "turn slightly left" }, { "slight_right", "turn slightly right" },
    { "sharp_left", "turn sharp left" }, { "sharp_right", "turn sharp right" },
    { "uturn", "make a U-turn" }, { "straight", "continue straight ahead" },
    { "keep_left", "keep left" }, { "keep_right", "keep right" },
    { "ramp", "take the ramp" }, { "exit", "take the exit" }, { "end_road", "at the end of the road" },
    { "roundabout", "enter the roundabout" },
    { "exit1", "and take the first exit" }, { "exit2", "and take the second exit" },
    { "exit3", "and take the third exit" }, { "exit4", "and take the fourth exit" },
    { "exit5", "and take the fifth exit" }, { "exit6", "and take the sixth exit" },
    { "arrive", "You have arrived at your destination" },
    { "arrive_soon", "you will reach your destination" },
    { "follow", "Follow the road" }, { "for", "for" },
    { "km5", "5 kilometres" }, { "km10", "10 kilometres" }, { "km20", "20 kilometres" },
    { "km30", "30 kilometres" }, { "km50", "50 kilometres" }, { "km100", "100 kilometres" },
    { "km200", "200 kilometres" },
    { "calculated", "The route has been calculated" },
    { "recalc", "The route is being recalculated" },
    { "noroute", "No route could be found" },
    { "nolink", "No data connection" },
    { NULL, NULL } };

enum { S_FAR = 1, S_MID = 2, S_NEAR = 4, S_FOLLOW = 8 };

static void add(utter_t *u, const char *clip)
{
    if (u->nclips >= MAX_CLIPS) return;
    strncpy(u->clip[u->nclips], clip, sizeof u->clip[0] - 1);
    u->clip[u->nclips][sizeof u->clip[0] - 1] = 0;
    u->nclips++;
    for (int i = 0; voice_clips[i][0]; i++)
        if (!strcmp(voice_clips[i][0], clip)) {
            size_t l = strlen(u->text);
            snprintf(u->text + l, sizeof u->text - l, "%s%s", l ? " " : "", voice_clips[i][1]);
            break;
        }
}

int step_spoken(const step_t *s)
{
    switch (s->type) {
    case M_TURN: case M_ENDOFROAD: case M_CONTINUE:
        return s->mod != D_STRAIGHT && s->mod != D_NONE;
    case M_NEWNAME:
        return s->mod == D_LEFT || s->mod == D_RIGHT || s->mod == D_SHARP_LEFT || s->mod == D_SHARP_RIGHT || s->mod == D_UTURN;
    case M_FORK: case M_ONRAMP: case M_OFFRAMP: case M_ROUNDABOUT: case M_ARRIVE:
        return 1;
    default:
        return 0;
    }
}

static const char *turn_clip(int mod)
{
    switch (mod) {
    case D_UTURN: return "uturn";
    case D_SHARP_LEFT: return "sharp_left";
    case D_LEFT: return "turn_left";
    case D_SLIGHT_LEFT: return "slight_left";
    case D_SLIGHT_RIGHT: return "slight_right";
    case D_RIGHT: return "turn_right";
    case D_SHARP_RIGHT: return "sharp_right";
    default: return "straight";
    }
}

static void add_manoeuvre(utter_t *u, const step_t *s, int imminent)
{
    switch (s->type) {
    case M_ENDOFROAD:
        add(u, "end_road"); add(u, turn_clip(s->mod)); break;
    case M_FORK:
        if (s->mod == D_STRAIGHT || s->mod == D_NONE) add(u, "straight");
        else add(u, s->mod <= D_SLIGHT_LEFT ? "keep_left" : "keep_right");
        break;
    case M_ONRAMP: add(u, "ramp"); break;
    case M_OFFRAMP: add(u, "exit"); break;
    case M_ROUNDABOUT:
        add(u, "roundabout");
        if (s->exit >= 1 && s->exit <= 6) {
            char c[8];
            snprintf(c, sizeof c, "exit%d", s->exit);
            add(u, c);
        }
        break;
    case M_ARRIVE: add(u, imminent ? "arrive" : "arrive_soon"); break;
    default: add(u, turn_clip(s->mod)); break;
    }
}

static const char *dist_clip(float m)
{
    static const struct { int m; const char *c; } t[] = {
        { 50, "d50" }, { 100, "d100" }, { 200, "d200" }, { 300, "d300" }, { 400, "d400" }, { 500, "d500" },
        { 800, "d800" }, { 1000, "d1000" }, { 2000, "d2000" }, { 3000, "d3000" } };
    int best = 0;
    float bd = 1e9f;
    for (unsigned i = 0; i < sizeof t / sizeof t[0]; i++) {
        float d = m > t[i].m ? m - t[i].m : t[i].m - m;
        if (d < bd) { bd = d; best = (int) i; }
    }
    return t[best].c;
}

static const char *mod_word(int mod)
{
    switch (mod) {
    case D_UTURN: return "Make a U-turn";
    case D_SHARP_LEFT: return "Turn sharp left";
    case D_LEFT: return "Turn left";
    case D_SLIGHT_LEFT: return "Bear left";
    case D_SLIGHT_RIGHT: return "Bear right";
    case D_RIGHT: return "Turn right";
    case D_SHARP_RIGHT: return "Turn sharp right";
    default: return "Continue";
    }
}

void step_text(const step_t *s, char *buf, int len)
{
    const char *road = s->name[0] ? s->name : s->ref;
    char what[64];
    switch (s->type) {
    case M_DEPART: snprintf(what, sizeof what, "Start"); break;
    case M_ARRIVE: snprintf(buf, len, "Destination"); return;
    case M_FORK: snprintf(what, sizeof what, s->mod == D_STRAIGHT || s->mod == D_NONE ? "Keep straight" : s->mod <= D_SLIGHT_LEFT ? "Keep left" : "Keep right"); break;
    case M_ONRAMP: snprintf(what, sizeof what, "Take the ramp"); break;
    case M_OFFRAMP: snprintf(what, sizeof what, "Take the exit"); break;
    case M_MERGE: snprintf(what, sizeof what, "Merge"); break;
    case M_ROUNDABOUT:
        if (s->exit) snprintf(what, sizeof what, "Roundabout, exit %d", s->exit);
        else snprintf(what, sizeof what, "Roundabout");
        break;
    default: snprintf(what, sizeof what, "%s", mod_word(s->mod)); break;
    }
    if (s->dest[0] && (s->type == M_FORK || s->type == M_ONRAMP || s->type == M_OFFRAMP || s->type == M_MERGE))
        snprintf(buf, len, "%s: %s", what, s->dest);
    else if (road[0])
        snprintf(buf, len, "%s: %s", what, road);
    else
        snprintf(buf, len, "%s", what);
}

void guide_start(guide_t *g, const route_t *r)
{
    memset(g, 0, sizeof *g);
    g->r = r;
    g->snap.seg = -1;
    g->next = -1;
    g->said = calloc(r->nsteps + 1, 1);
    g->remain_m = r->dist;
    g->remain_s = r->dur;
}

void guide_stop(guide_t *g)
{
    free(g->said);
    memset(g, 0, sizeof *g);
    g->next = -1;
}

static int next_spoken(const route_t *r, int after)
{
    for (int j = after + 1; j < r->nsteps; j++)
        if (step_spoken(&r->steps[j])) return j;
    return -1;
}

int guide_update(guide_t *g, double lat, double lon, float v, utter_t *u)
{
    const route_t *r = g->r;
    int flags = 0;
    if (!r || !g->said) return 0;
    memset(u, 0, sizeof *u);
    route_snap(r, lat, lon, &g->snap);
    float p = g->snap.progress;

    /* which step are we on, what comes next */
    int step = g->step;
    if (step >= r->nsteps) step = r->nsteps - 1;
    while (step > 0 && r->steps[step].at > p + 1.0f) step--;
    while (step + 1 < r->nsteps && r->steps[step + 1].at <= p + 1.0f) step++;
    g->step = step;
    g->next = next_spoken(r, step);
    g->to_next = g->next >= 0 ? r->steps[g->next].at - p : r->dist - p;
    if (g->to_next < 0) g->to_next = 0;

    g->remain_m = r->dist - p;
    {
        const step_t *cur = &r->steps[step];
        float frac = cur->len > 1 ? 1.0f - (p - cur->at) / cur->len : 0;
        if (frac < 0) frac = 0;
        if (frac > 1) frac = 1;
        float t = cur->dur * frac;
        for (int j = step + 1; j < r->nsteps; j++) t += r->steps[j].dur;
        g->remain_s = t;
    }

    /* off the route? tolerate GPS noise and wide junctions */
    if (g->snap.lateral > 50.0f) {
        if (++g->off_count >= 4 && v > 1.5f) flags |= G_OFFROUTE;
        return flags;
    }
    g->off_count = 0;

    if (g->arrived) return flags;
    /* at the destination, whatever the last steps looked like */
    if (g->remain_m <= 30.0f) {
        add(u, "arrive");
        g->arrived = 1;
        return flags | G_SPEAK | G_ARRIVED;
    }
    if (g->next < 0) return flags;
    const step_t *n = &r->steps[g->next];
    uint8_t *said = &g->said[g->next];
    float d = g->to_next;

    float near_d = v * 4.0f;
    if (near_d < 35) near_d = 35;
    if (near_d > 160) near_d = 160;
    float mid_d = v < 14 ? 200 : v < 25 ? 400 : 800;

    /* the manoeuvre after this one, when it follows closely */
    int n2 = next_spoken(r, g->next);
    int chain = n2 >= 0 && r->steps[n2].at - n->at < 150.0f && n->type != M_ARRIVE;

    if (!(*said & S_NEAR) && d <= near_d && n->type != M_ARRIVE) {
        add(u, "now");
        add_manoeuvre(u, n, 1);
        if (chain) {
            add(u, "then"); add_manoeuvre(u, &r->steps[n2], 0);
            g->said[n2] |= S_MID | S_FAR | S_FOLLOW;        /* announced here; only its "now" remains */
        }
        *said |= S_NEAR | S_MID | S_FAR | S_FOLLOW;
        return flags | G_SPEAK;
    }
    if (!(*said & S_MID) && d <= mid_d + v * 2.0f && d > near_d * 1.8f) {
        add(u, "in"); add(u, dist_clip(d));
        add_manoeuvre(u, n, 0);
        if (chain) { add(u, "then"); add_manoeuvre(u, &r->steps[n2], 0); }
        *said |= S_MID | S_FAR | S_FOLLOW;
        return flags | G_SPEAK;
    }
    if (!(*said & S_FAR) && v > 14 && d <= 2000.0f + v * 2.0f && d > 1500.0f) {
        add(u, "in"); add(u, "d2000");
        add_manoeuvre(u, n, 0);
        *said |= S_FAR | S_FOLLOW;
        return flags | G_SPEAK;
    }
    if (!(*said & S_FOLLOW) && d > 5000.0f) {
        static const struct { int km; const char *c; } k[] = {
            { 200, "km200" }, { 100, "km100" }, { 50, "km50" }, { 30, "km30" }, { 20, "km20" }, { 10, "km10" }, { 5, "km5" } };
        add(u, "follow");
        for (unsigned i = 0; i < sizeof k / sizeof k[0]; i++)
            if (d >= k[i].km * 1000.0f) { add(u, "for"); add(u, k[i].c); break; }
        *said |= S_FOLLOW;
        return flags | G_SPEAK;
    }
    return flags;
}
