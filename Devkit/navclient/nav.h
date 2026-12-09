/* nav.h: declarations shared by the Windows CE side of the navigation client. */
#ifndef NAV_H
#define NAV_H
#include <winsock2.h>
#include <windows.h>
#include "navcore.h"

#define NAV_VERSION "0.2"

/* ---- util.c: configuration and log ---------------------------------------- */
typedef struct {
    char tile_url[256];         /* {z} {x} {y} */
    char tile_url_night[256];   /* optional dark style; without it day tiles are recoloured */
    char attribution[96];
    char font_face[40], font_file[MAX_PATH];
    int tile_scale;             /* 2 = draw tiles twice as large (bigger roads and labels) */
    int show_speed;
    char route_url[400];        /* {from} {to} as "lon,lat"; {bearing} optional */
    char geocode_url[400];      /* {q}, optional {lat} {lon} */
    char traffic_url[300];      /* JSON feed of current obstructions (traffic.c); empty: no traffic warnings */
    char map_file[260];         /* offline vector map (.vmap, see mkvmap.py); tiles outside it come from tile_url */
    char suggest_url[400];      /* the same, asked while typing; empty: no suggestions */
    char user_agent[96];
    char proxy_host[64];
    int proxy_port;
    wchar_t gps_port[16];
    int gps_baud;
    wchar_t dir[MAX_PATH];      /* folder of the exe, with trailing backslash */
    wchar_t cache_dir[MAX_PATH];
    int http_port, appcom_port;
    double home_lat, home_lon;
    int zoom, min_zoom, max_zoom;
    int heading_up, voice, night, precision, mem_tiles, voice_dump, net_debug, net_timeout;
    int audio_claim;            /* priority for announcing our voice to the car radio (AppCom 29); 0: do not */
    int link_window;            /* value for the network adapter's window setting; 0: leave it alone */
    int link_window_test;       /* 1: measure the download speed with several window values at start */
    char cafile[MAX_PATH];
} config_t;
extern config_t cfg;
extern int g_night;             /* night colours in effect (cfg.night: 0 day, 1 night, 2 by the sun) */
void cfg_load(void);
void nlog(const char *fmt, ...);
void to_wide(const char *utf8, wchar_t *out, int n);
void to_utf8(const wchar_t *w, char *out, int n);

/* ---- net.c: HTTP(S) client with keep-alive --------------------------------- */
typedef struct {
    int status; char *body; int len; char ctype[48];
    int packed;                 /* bytes received if it came gzipped */
    char location[1800];        /* where a 3xx answer points; redirects are not followed */
} http_resp_t;
void net_init(void);
void link_init(void);                   /* link.c: logs the addresses and the dial-up link */
/* 0 = got an answer (see status), <0 = no connection; free r->body afterwards */
int http_get(const char *url, http_resp_t *r);
void url_encode(const char *in, char *out, int outlen);
extern volatile LONG net_urgent;        /* >0 while a search or route request runs: tile downloads wait */
extern volatile LONG net_fail_streak;   /* consecutive failed requests */
extern volatile DWORD net_last_ok;      /* GetTickCount of the last good answer, 0 = never */

/* ---- tiles.c ---------------------------------------------------------------- */
#define TILE 256
void tiles_init(HWND notify);
/* pixels (RGB565, 256x256) if the tile is in memory; otherwise NULL and the
 * tile is queued for loading; the window gets WM_APP_TILE when it arrives */
const uint16_t *tile_get(int z, int x, int y);
const uint16_t *tile_peek(int z, int x, int y);         /* memory only, never queues */
void tile_prefetch(int z, int x, int y);                /* download to the disk cache */
void tiles_flush(void);                                 /* drop decoded tiles (day/night switch) */
void tiles_stats(int *queued, int *mem, int *net, int *disk);

/* ---- gps.c ------------------------------------------------------------------ */
typedef struct {
    int valid;                  /* has a current fix */
    double lat, lon;
    float speed;                /* m/s */
    float heading;              /* degrees, kept while standing */
    int sats, fixes;            /* sats -1: the position comes from Navigon */
    int year, month, day, hour, minute;     /* UTC from the receiver, year 0 = not known yet */
    DWORD tick;                 /* when the last sentence arrived */
    int limit;                  /* speed limit of the road in km/h as Navigon knows it, 0 = unknown */
} gps_t;
void gps_init(HWND notify);
void gps_get(gps_t *out);
void gps_feed_position(double lat, double lon);     /* from Navigon over AppCom */
void gps_feed_speed(int kmh, int limit);

/* ---- traffic.c -------------------------------------------------------------- */
typedef struct {
    int type;                   /* the feed's own: 4 jam, 5 incident, 7 closure */
    char road[12], what[48], where[120];
    double lat, lon;
    int delay_min, length_m;
    float progress;             /* metres along the route to the head of the queue, once matched to a route */
    float from;                 /* metres along the route to its tail */
} jam_t;
extern volatile LONG traffic_active;
void traffic_init(HWND notify);
void traffic_refresh(void);
int traffic_on_route(const route_t *r, jam_t *out, int max);

/* ---- places.c --------------------------------------------------------------- */
typedef struct { int fav; double lat, lon; char name[96]; } saved_t;
void saved_load(void);                          /* also restores the voice switch */
void saved_store(void);
int saved_count(void);                          /* favourites first, then recent places, newest first */
const saved_t *saved_get(int i);
void saved_visit(double lat, double lon, const char *name);
void saved_toggle(int i);

/* ---- voice.c ---------------------------------------------------------------- */
void voice_init(void);
void voice_say(const utter_t *u);
void voice_say_clip(const char *clip);

/* ---- search.c --------------------------------------------------------------- */
typedef struct { double lat, lon; char name[160]; } place_t;
int geocode_at(const char *tmpl, const char *query, double near_lat, double near_lon, place_t *out, int max, char *err, int errlen);
int geocode(const char *query, double near_lat, double near_lon, place_t *out, int max, char *err, int errlen);

/* ---- httpd.c, appcom.c: destinations from outside --------------------------- */
typedef struct { int have_ll; double lat, lon; char query[240]; char name[96]; } dest_t;
void httpd_init(HWND notify);
void httpd_address(char *out, int n);      /* "address:port" for the phone, or empty */
void appcom_init(HWND notify);
void appcom_sound(int released);        /* tell the VW menu our voice starts (0) or has ended (1) */
void app_status_json(char *out, int len);               /* main.c */
void app_steps_text(char *out, int len);

/* ---- window messages -------------------------------------------------------- */
#define WM_APP_TILE   (WM_APP + 1)
#define WM_APP_GPS    (WM_APP + 2)
#define WM_APP_ROUTE  (WM_APP + 3)  /* wParam request id, lParam route_t* or NULL */
#define WM_APP_DEST   (WM_APP + 4)  /* lParam dest_t* (malloc) */
#define WM_APP_PLACES (WM_APP + 5)  /* wParam count, lParam place_t* (malloc) */
#define WM_APP_STOP   (WM_APP + 6)
#define WM_APP_TRAFFIC (WM_APP + 8) /* a new list of obstructions has arrived */
#define WM_APP_SUGGEST (WM_APP + 7) /* wParam count, lParam place_t* (malloc), [count] holds the query */

#endif
