/*
 * places.c: destinations worth keeping. Every destination a route was
 * calculated to is remembered (the 20 most recent), any of them can be made
 * a favourite, and both lists live in saved.txt next to the program:
 *
 *   voice=1
 *   F|52.51628|13.37770|Brandenburger Tor, Berlin
 *   R|52.52194|13.41321|Alexanderplatz, Berlin
 *
 * Favourites come first, then the recent ones, newest first. The file never
 * leaves the device.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "nav.h"

#define MAX_FAV 30
#define MAX_RECENT 20

static saved_t g_saved[MAX_FAV + MAX_RECENT];
static int g_nsaved;

int saved_count(void) { return g_nsaved; }
const saved_t *saved_get(int i) { return i >= 0 && i < g_nsaved ? &g_saved[i] : NULL; }

static FILE *open_file(const wchar_t *mode)
{
    wchar_t path[MAX_PATH];
    wsprintfW(path, L"%ssaved.txt", cfg.dir);
    return _wfopen(path, mode);
}

void saved_load(void)
{
    char line[400];
    FILE *f = open_file(L"r");
    g_nsaved = 0;
    if (!f) return;
    while (fgets(line, sizeof line, f)) {
        char *a, *b, *c, *e = line + strlen(line);
        while (e > line && (e[-1] == '\n' || e[-1] == '\r')) *--e = 0;
        if (!strncmp(line, "voice=", 6)) { cfg.voice = atoi(line + 6) != 0; continue; }
        if ((line[0] != 'F' && line[0] != 'R') || line[1] != '|' || g_nsaved >= MAX_FAV + MAX_RECENT) continue;
        a = line + 2;
        if (!(b = strchr(a, '|')) || !(c = strchr(b + 1, '|')) || !c[1]) continue;
        g_saved[g_nsaved].fav = line[0] == 'F';
        g_saved[g_nsaved].lat = atof(a); g_saved[g_nsaved].lon = atof(b + 1);
        strncpy(g_saved[g_nsaved].name, c + 1, sizeof g_saved[0].name - 1);
        g_saved[g_nsaved].name[sizeof g_saved[0].name - 1] = 0;
        g_nsaved++;
    }
    fclose(f);
    /* favourites first, whatever order the file had */
    for (int i = 1; i < g_nsaved; i++) {
        saved_t t = g_saved[i];
        int j = i - 1;
        while (j >= 0 && t.fav && !g_saved[j].fav) { g_saved[j + 1] = g_saved[j]; j--; }
        g_saved[j + 1] = t;
    }
}

void saved_store(void)
{
    FILE *f = open_file(L"w");
    if (!f) { nlog("saved: cannot write saved.txt"); return; }
    fprintf(f, "voice=%d\n", cfg.voice ? 1 : 0);
    for (int i = 0; i < g_nsaved; i++)
        fprintf(f, "%c|%.5f|%.5f|%s\n", g_saved[i].fav ? 'F' : 'R', g_saved[i].lat, g_saved[i].lon, g_saved[i].name);
    fclose(f);
}

static int first_recent(void)
{
    int i = 0;
    while (i < g_nsaved && g_saved[i].fav) i++;
    return i;
}

static void remove_at(int i)
{
    memmove(&g_saved[i], &g_saved[i + 1], (size_t) (g_nsaved - i - 1) * sizeof g_saved[0]);
    g_nsaved--;
}

static void insert_at(int i, const saved_t *s)
{
    memmove(&g_saved[i + 1], &g_saved[i], (size_t) (g_nsaved - i) * sizeof g_saved[0]);
    g_saved[i] = *s;
    g_nsaved++;
}

/* a destination was navigated to: it becomes the newest recent place */
void saved_visit(double lat, double lon, const char *name)
{
    saved_t s;
    int fr;
    if (!name || !name[0]) return;
    for (int i = 0; i < g_nsaved; i++)
        if (dist_m(g_saved[i].lat, g_saved[i].lon, lat, lon) < 60) {
            if (g_saved[i].fav) return;                 /* a favourite stays where it is */
            remove_at(i);
            break;
        }
    memset(&s, 0, sizeof s);
    s.lat = lat; s.lon = lon;
    strncpy(s.name, name, sizeof s.name - 1);
    for (char *p = s.name; *p; p++) if (*p == '|' || *p == '\n' || *p == '\r') *p = ' ';
    fr = first_recent();
    if (g_nsaved - fr >= MAX_RECENT) g_nsaved--;        /* the oldest falls off */
    insert_at(fr, &s);
    saved_store();
}

/* make entry i a favourite, or an ordinary recent place again */
void saved_toggle(int i)
{
    saved_t s;
    int fr;
    if (i < 0 || i >= g_nsaved) return;
    s = g_saved[i];
    fr = first_recent();
    if (!s.fav && fr >= MAX_FAV) return;
    remove_at(i);
    s.fav = !s.fav;
    fr = first_recent();
    if (!s.fav && g_nsaved - fr >= MAX_RECENT) g_nsaved--;
    insert_at(fr, &s);                                  /* last favourite, or newest recent */
    saved_store();
}
