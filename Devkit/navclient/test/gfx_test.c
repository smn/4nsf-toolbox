/* Renders the pictograms and sample cards into a PPM so the look can be
 * judged on the host:  gfx_test out.ppm                                       */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../navcore.h"
#include "../gfx.h"

int main(int argc, char **argv)
{
    int W = 480, H = 272;
    uint16_t *fb = malloc(W * H * 2);
    for (int i = 0; i < W * H; i++) fb[i] = gfx_rgb(236, 234, 228);
    gfx_target(fb, W, H);
    /* a route with casing over a "map" */
    static const float route[][2] = { { 40, 250 }, { 120, 200 }, { 150, 120 }, { 260, 110 }, { 300, 180 }, { 430, 150 } };
    for (int pass = 0; pass < 2; pass++)
        for (int i = 0; i < 5; i++)
            gfx_line(route[i][0], route[i][1], route[i + 1][0], route[i + 1][1], pass ? 6.5f : 10.0f,
                     pass ? gfx_rgb(40, 132, 255) : gfx_rgb(16, 74, 190), 32);
    gfx_puck(120, 200, 30, gfx_rgb(20, 120, 255));
    /* the manoeuvre card and a row of all pictograms */
    gfx_rrect(8, 10, 236, 70, 12, 0x0000, 8);
    gfx_rrect(6, 6, 236, 70, 12, gfx_rgb(22, 24, 28), 30);
    gfx_glyph(40, 41, 56, M_TURN, D_RIGHT, 0, 0xFFFF);
    struct { int t, m, a; } g[] = { { M_TURN, D_STRAIGHT, 0 }, { M_TURN, D_SLIGHT_LEFT, 0 }, { M_TURN, D_LEFT, 0 }, { M_TURN, D_SHARP_LEFT, 0 },
        { M_TURN, D_UTURN, 0 }, { M_TURN, D_SLIGHT_RIGHT, 0 }, { M_TURN, D_SHARP_RIGHT, 0 }, { M_FORK, D_SLIGHT_LEFT, 0 },
        { M_FORK, D_SLIGHT_RIGHT, 0 }, { M_OFFRAMP, D_SLIGHT_RIGHT, 0 }, { M_ROUNDABOUT, 0, -90 }, { M_ROUNDABOUT, 0, 0 },
        { M_ROUNDABOUT, 0, 120 }, { M_ARRIVE, 0, 0 } };
    gfx_rrect(6, 84, 468, 44, 10, gfx_rgb(22, 24, 28), 30);
    for (unsigned i = 0; i < sizeof g / sizeof g[0]; i++) gfx_glyph(28 + i * 33, 106, 34, g[i].t, g[i].m, g[i].a, 0xFFFF);
    /* lane bar */
    gfx_rrect(300, 10, 150, 36, 8, gfx_rgb(22, 24, 28), 30);
    {
        unsigned lanes[5] = { 1 << D_LEFT, (1 << D_LEFT) | (1 << D_STRAIGHT), 1 << D_STRAIGHT, (1 << D_STRAIGHT) | (1 << D_RIGHT), 1 << D_SLIGHT_RIGHT };
        for (int i = 0; i < 5; i++) {
            if (i < 2) gfx_rrect(306 + i * 28 + 1, 13, 26, 30, 6, gfx_rgb(52, 58, 68), 32);
            gfx_lane(306 + i * 28 + 14, 28, 26, 20, lanes[i], i < 2 ? 0xFFFF : gfx_rgb(110, 115, 120));
        }
    }
    FILE *f = fopen(argc > 1 ? argv[1] : "gfx.ppm", "wb");
    fprintf(f, "P6 %d %d 255\n", W, H);
    for (int i = 0; i < W * H; i++) {
        unsigned char rgb[3] = { (fb[i] >> 11) << 3, ((fb[i] >> 5) & 63) << 2, (fb[i] & 31) << 3 };
        fwrite(rgb, 1, 3, f);
    }
    fclose(f);
    return 0;
}
