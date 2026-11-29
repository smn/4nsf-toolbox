/* vmap_test.c: draw a piece of a .vmap file on the host, with the code the
 * device uses, into a PPM picture.
 *   vmap_test map.vmap lat lon zoom [night] [cols rows] > out.ppm */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include <time.h>
#define STB_IMAGE_IMPLEMENTATION
#define STBI_NO_STDIO
#define STBI_ONLY_PNG
#include "stb_image.h"
#include "../vmap.h"

int main(int argc, char **argv)
{
    static uint16_t tile[256 * 256];
    double lat, lon, n;
    int z, night, cols, rows, x0, y0, drawn = 0;
    unsigned char *img;
    clock_t t0;
    if (argc < 5) { fprintf(stderr, "usage: vmap_test map.vmap lat lon zoom [night] [cols rows] > out.ppm\n"); return 2; }
    if (!vmap_open(argv[1])) { fprintf(stderr, "cannot open %s\n", argv[1]); return 1; }
    lat = atof(argv[2]); lon = atof(argv[3]); z = atoi(argv[4]);
    night = argc > 5 ? atoi(argv[5]) : 0;
    cols = argc > 7 ? atoi(argv[6]) : 4; rows = argc > 7 ? atoi(argv[7]) : 3;
    n = pow(2, z);
    x0 = (int) ((lon + 180) / 360 * n) - cols / 2;
    y0 = (int) ((1 - asinh(tan(lat * M_PI / 180)) / M_PI) / 2 * n) - rows / 2;
    img = calloc(cols * 256 * rows * 256, 3);
    t0 = clock();
    for (int ty = 0; ty < rows; ty++)
        for (int tx = 0; tx < cols; tx++) {
            if (!vmap_render(z, x0 + tx, y0 + ty, tile, night)) continue;
            drawn++;
            for (int y = 0; y < 256; y++)
                for (int x = 0; x < 256; x++) {
                    uint16_t p = tile[y * 256 + x];
                    unsigned char *o = img + ((ty * 256 + y) * cols * 256 + tx * 256 + x) * 3;
                    o[0] = (p >> 11) << 3; o[1] = ((p >> 5) & 63) << 2; o[2] = (p & 31) << 3;
                }
        }
    fprintf(stderr, "%d of %d tiles at zoom %d, %.1f ms per tile on this machine; %d places in the file\n", drawn, cols * rows, z,
            (clock() - t0) * 1000.0 / CLOCKS_PER_SEC / (drawn ? drawn : 1), vmap_place_count());
    printf("P6\n%d %d\n255\n", cols * 256, rows * 256);
    fwrite(img, 3, cols * 256 * rows * 256, stdout);
    return 0;
}
