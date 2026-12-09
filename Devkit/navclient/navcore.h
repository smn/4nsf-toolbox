/*
 * navcore: the portable part of the navigation client. No Windows headers
 * here, so json.c, route.c and guide.c also build on the host for the tests
 * in test/ (make -C Devkit navclient-test).
 */
#ifndef NAVCORE_H
#define NAVCORE_H
#include <stddef.h>
#include <stdint.h>

/* ---- json.c: small in-place DOM parser ------------------------------------ */
enum { J_NULL, J_BOOL, J_NUM, J_STR, J_ARR, J_OBJ };
typedef struct jv {
    uint8_t type;
    const char *key;            /* member name when inside an object */
    struct jv *next;            /* next sibling */
    union { double num; const char *str; struct jv *child; int b; } u;
} jv;
typedef struct jarena jarena;
jv *json_parse(char *text, jarena **arena);     /* modifies text; NULL on error */
void json_free(jarena *arena);
jv *j_get(const jv *obj, const char *key);
jv *j_idx(const jv *arr, int i);
int j_len(const jv *v);
const char *j_str(const jv *v, const char *dflt);
double j_num(const jv *v, double dflt);

/* ---- route.c --------------------------------------------------------------- */
enum { M_NONE, M_DEPART, M_TURN, M_CONTINUE, M_NEWNAME, M_FORK, M_ONRAMP, M_OFFRAMP,
       M_MERGE, M_ROUNDABOUT, M_EXIT_ROUNDABOUT, M_ENDOFROAD, M_ARRIVE, M_OTHER };
enum { D_NONE, D_UTURN, D_SHARP_LEFT, D_LEFT, D_SLIGHT_LEFT, D_STRAIGHT,
       D_SLIGHT_RIGHT, D_RIGHT, D_SHARP_RIGHT };
#define LANE_VALID 0x8000       /* lane leads along the route; low bits: 1 << D_xxx */

typedef struct {
    uint8_t type, mod, exit, nlanes;
    int16_t angle;              /* bearing change of the manoeuvre, degrees, + = right; for a
                                   roundabout: from entering to leaving it */
    uint16_t lanes[8];
    int pt;                     /* vertex index of the manoeuvre point */
    float at;                   /* metres from the start of the route */
    float len, dur;             /* length and duration of the step that starts here */
    char name[64], ref[24], dest[64];
} step_t;

typedef struct {
    int npts;
    double *lat, *lon;
    uint32_t *wx, *wy;          /* web mercator, 2^30 units across the world */
    float *cum;                 /* metres from the start at each vertex */
    int nsteps;
    step_t *steps;
    float dist, dur;
    char dname[96];             /* destination label for the display */
} route_t;

#define WORLD_BITS 30
void world_from_ll(double lat, double lon, uint32_t *wx, uint32_t *wy);
void ll_from_world(uint32_t wx, uint32_t wy, double *lat, double *lon);
double dist_m(double lat1, double lon1, double lat2, double lon2);

/* is it night at this place? UTC date and time; uses the sun's elevation */
int sun_is_down(double lat, double lon, int year, int month, int day, int hour, int minute);

/* parse an OSRM v5 / Mapbox Directions v5 response; json is modified */
route_t *route_parse(char *json, int precision, char *err, int errlen);
void route_free(route_t *r);

typedef struct {
    int seg;                    /* segment the position was matched to, -1 = unknown */
    float progress;             /* metres along the route */
    float lateral;              /* metres off the route */
    float bearing;              /* bearing of the matched segment, degrees */
} snap_t;
void route_snap(const route_t *r, double lat, double lon, snap_t *s);

/* ---- guide.c ---------------------------------------------------------------- */
#define MAX_CLIPS 12
typedef struct {
    int nclips;
    char clip[MAX_CLIPS][20];   /* voice clip names, played in order */
    char text[200];             /* the same announcement as text */
} utter_t;

enum { G_SPEAK = 1, G_OFFROUTE = 2, G_ARRIVED = 4 };

typedef struct {
    const route_t *r;
    snap_t snap;
    int step;                   /* index of the step being driven */
    int next;                   /* index of the next announced manoeuvre, -1 = none */
    float to_next;              /* metres to it */
    float remain_m, remain_s;
    uint8_t *said;              /* per step: announcement stages already spoken */
    int off_count;
    int arrived;
    int started;
} guide_t;

void guide_start(guide_t *g, const route_t *r);
void guide_stop(guide_t *g);
/* feed one position fix; speed in m/s; returns G_ flags, fills u when G_SPEAK */
int guide_update(guide_t *g, double lat, double lon, float speed, utter_t *u);
/* "Turn left onto Schillerstrasse" */
void step_text(const step_t *s, char *buf, int len);
/* announce worthy? ("new name, straight" and merges are shown but not spoken) */
int step_spoken(const step_t *s);
/* the full list of clip names the voice set must contain, NULL terminated,
 * each followed by its spoken text */
extern const char *const voice_clips[][2];

/* ---- share.c --------------------------------------------------------------- */
enum { SHARE_NONE, SHARE_POINT, SHARE_TEXT, SHARE_FOLLOW };
int share_parse(const char *in, double *lat, double *lon, char *name, int nn, char *query, int nq);

#endif
