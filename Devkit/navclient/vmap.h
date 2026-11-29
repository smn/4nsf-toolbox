/* vmap.h: an offline vector map in one file, drawn into the same 256 pixel
 * tiles the raster sources deliver. Built on a PC by tools/mkvmap.py from an
 * OpenStreetMap extract. Portable: the host test renders with the same code. */
#ifndef VMAP_H
#define VMAP_H
#include <stdint.h>

/* open the map file; 1 on success. Call once, before the tile threads start. */
int vmap_open(const char *path);
int vmap_loaded(void);
/* lowest zoom level the file has data for */
int vmap_min_zoom(void);
/* draw tile z/x/y into out (256 x 256, RGB565). Returns 1 when the tile lies
 * inside the map's coverage (out is then completely painted), 0 otherwise.
 * Safe to call from several threads; the calls are serialized. */
int vmap_render(int z, int x, int y, uint16_t *out, int night);
/* 1 if tile z/x/y lies inside the map's coverage */
int vmap_covers(int z, int x, int y);

/* place names, most important first. wx, wy are 32-bit fractions of the world
 * (x: 0 = 180 W, y: 0 = 85.05 N); rank 1 city, 2 town, 3 village, 4 suburb,
 * 5 hamlet or neighbourhood. */
typedef struct { uint32_t wx, wy; int rank; const char *name; } vplace_t;
int vmap_place_count(void);
const vplace_t *vmap_place(int i);
/* the zoom level from which a place of this rank is worth showing */
int vmap_place_zoom(int rank);

#endif
