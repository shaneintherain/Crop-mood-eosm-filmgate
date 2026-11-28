/* Tests for src/boot-glow.h (the start-up screen's orange glow) - run on a computer, see tests/run.sh.
 * With an argument (a folder), also writes a few frames there as .ppm pictures to look at. */
#include <stdio.h>
#include <stdint.h>
#include <string.h>
#include <stdlib.h>
#include "boot-logo-spans.inc"
#include "boot-glow.h"

#define COUNT(x) ((int)(sizeof(x) / sizeof((x)[0])))
static int failures = 0, checks = 0;
#define CHECK(cond, ...) do { checks++; if (!(cond)) { failures++; printf("FAIL: " __VA_ARGS__); printf("\n"); } } while (0)

enum { BG = 2, ORANGE = 0x13 };
static const uint8_t colors[8] = { 60, 70, 1, ORANGE, 50, 62, 1, 1 };

static int first_span(int y)
{
    for (int i = 0; i < COUNT(boot_logo_spans); i++)
        if (boot_logo_spans[i].y >= y) return i;
    return COUNT(boot_logo_spans);
}

static void save(const char * dir, int ms, const uint8_t * map)
{
    static uint8_t img[480][720];
    char path[512];
    memset(img, BG, sizeof(img));
    for (int i = 0; i < COUNT(boot_logo_spans); i++)
        for (int x = 0; x < boot_logo_spans[i].width; x++)
            img[boot_logo_spans[i].y][boot_logo_spans[i].x + x] = colors[(boot_logo_spans[i].color - 26) & 7];
    for (int y = BOOT_GLOW_Y0; y < BOOT_GLOW_Y0 + BOOT_GLOW_H; y++)
        boot_glow_row(&img[y][BOOT_GLOW_X0], map, y, boot_glow_amp(ms), ORANGE, BG,
            boot_logo_spans, COUNT(boot_logo_spans), first_span(y), colors);
    snprintf(path, sizeof(path), "%s/glow_%04d.ppm", dir, ms);
    FILE * f = fopen(path, "wb");
    if (!f) return;
    fprintf(f, "P6 720 480 255\n");
    for (int y = 0; y < 480; y++)
        for (int x = 0; x < 720; x++)
        {
            int c = img[y][x];
            uint8_t rgb[3];
            if (c == ORANGE) { rgb[0] = 245; rgb[1] = 125; rgb[2] = 20; }
            else if (c == BG) { rgb[0] = rgb[1] = rgb[2] = 0; }
            else if (c == 1) { rgb[0] = rgb[1] = rgb[2] = 255; }
            else { rgb[0] = rgb[1] = rgb[2] = (uint8_t)((c - 38) * 100 / 41 * 255 / 100); }
            fwrite(rgb, 1, 3, f);
        }
    fclose(f);
}

int main(int argc, char ** argv)
{
    uint8_t * map = malloc(BOOT_GLOW_W * BOOT_GLOW_H);
    uint8_t tmp[BOOT_GLOW_W > BOOT_GLOW_H ? BOOT_GLOW_W : BOOT_GLOW_H];
    uint8_t row[BOOT_GLOW_W];

    /* the box stays on the 720x480 canvas and clear of the line under the wordmark (y 300) */
    CHECK(BOOT_GLOW_X0 >= 0 && BOOT_GLOW_X0 + BOOT_GLOW_W <= 720, "glow box is off the canvas sideways");
    CHECK(BOOT_GLOW_Y0 >= 42 && BOOT_GLOW_Y0 + BOOT_GLOW_H <= 295, "glow box runs into the bands or the subtitle");

    /* spans sorted by y (boot_glow_row relies on it) */
    for (int i = 1; i < COUNT(boot_logo_spans); i++)
        CHECK(boot_logo_spans[i].y >= boot_logo_spans[i - 1].y, "spans not sorted by y at %d", i);

    boot_glow_build(map, boot_logo_spans, COUNT(boot_logo_spans), tmp);

    /* strongest right round the letters, nothing at the edges of the box (no hard cut) */
    int peak = 0;
    for (int i = 0; i < BOOT_GLOW_W * BOOT_GLOW_H; i++) if (map[i] > peak) peak = map[i];
    CHECK(peak > 120 && peak <= 210, "peak glow %d (expected 120..210: 80 %% density at most)", peak);
    for (int x = 0; x < BOOT_GLOW_W; x++)
        CHECK(map[x] == 0 && map[(BOOT_GLOW_H - 1) * BOOT_GLOW_W + x] == 0, "glow reaches the top/bottom edge of its box at x %d", x + BOOT_GLOW_X0);
    for (int y = 0; y < BOOT_GLOW_H; y++)
        CHECK(map[y * BOOT_GLOW_W] == 0 && map[y * BOOT_GLOW_W + BOOT_GLOW_W - 1] == 0, "glow reaches the side of its box at y %d", y + BOOT_GLOW_Y0);

    /* breathing: starts dark, fades in, then stays between 60 % and 100 % */
    CHECK(boot_glow_amp(0) == 0, "glow must start dark");
    for (int ms = 0; ms < 800; ms += 20)
        CHECK(boot_glow_amp(ms + 20) >= boot_glow_amp(ms) - 70, "fade-in jumps at %d ms", ms);
    for (int ms = 800; ms < 6000; ms += 10)
    {
        int a = boot_glow_amp(ms);
        CHECK(a >= 150 && a <= 255, "amp %d at %d ms", a, ms);
    }

    /* every row: the splash's own pixels come out unchanged, the rest is orange or background */
    for (int amp = 0; amp <= 255; amp += 255)
        for (int y = BOOT_GLOW_Y0; y < BOOT_GLOW_Y0 + BOOT_GLOW_H; y++)
        {
            boot_glow_row(row, map, y, amp, ORANGE, BG, boot_logo_spans, COUNT(boot_logo_spans), first_span(y), colors);
            for (int i = first_span(y); i < COUNT(boot_logo_spans) && boot_logo_spans[i].y == y; i++)
                for (int x = boot_logo_spans[i].x; x < boot_logo_spans[i].x + boot_logo_spans[i].width; x++)
                    if (x >= BOOT_GLOW_X0 && x < BOOT_GLOW_X0 + BOOT_GLOW_W)
                        CHECK(row[x - BOOT_GLOW_X0] == colors[(boot_logo_spans[i].color - 26) & 7], "splash pixel %d,%d overwritten", x, y);
            if (!amp)
                for (int x = 0; x < BOOT_GLOW_W; x++)
                    CHECK(row[x] != ORANGE, "amp 0 must show no glow (row %d)", y);
        }

    if (argc > 1)
        for (int ms = 0; ms <= 2400; ms += 400)
            save(argv[1], ms, map);

    free(map);
    printf("glow_tests: %d checks, %d failed\n", checks, failures);
    return failures != 0;
}
