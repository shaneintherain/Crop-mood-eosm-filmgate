/* Tests for src/boot-anim.h (the start-up screen's animation) - run on a computer,
 * see tests/run.sh.  With arguments (a folder [, a step in ms]), also writes frames there as .ppm
 * pictures to look at. */
#include <stdio.h>
#include <stdint.h>
#include <string.h>
#include <stdlib.h>
#define COLOR_GRAY(percent) (38 + (percent) * 41 / 100)   /* as in src/bmp.h */
#include "boot-logo-spans.inc"
#include "boot-anim.h"

#define COUNT(x) ((int)(sizeof(x) / sizeof((x)[0])))
static int failures = 0, checks = 0;
#define CHECK(cond, ...) do { checks++; if (!(cond)) { failures++; printf("FAIL: " __VA_ARGS__); printf("\n"); } } while (0)

enum { BG = 2, WHITE = 1, ORANGE = 0x13 };
static const uint8_t colors[8] = { COLOR_GRAY(35), COLOR_GRAY(70), WHITE, ORANGE, COLOR_GRAY(25), COLOR_GRAY(60), WHITE, WHITE };
static uint16_t first[481];
static int sub_x0 = 720, sub_x1 = 0;

static int in_anim_rows(int y)
{
    return (y >= BOOT_WORD_Y0 && y <= BOOT_WORD_Y1) || (y >= BOOT_SUB_Y0 && y <= BOOT_SUB_Y1);
}

/* the whole screen at ms, as the camera draws it */
static void frame(uint8_t img[480][720], int ms)
{
    memset(img, BG, 480 * 720);
    for (int i = 0; i < COUNT(boot_logo_spans); i++)
        if (!in_anim_rows(boot_logo_spans[i].y))
            for (int x = 0; x < boot_logo_spans[i].width; x++)
                img[boot_logo_spans[i].y][boot_logo_spans[i].x + x] = colors[(boot_logo_spans[i].color - 26) & 7];
    int scale, fade;
    boot_anim_word(ms, &scale, &fade);
    for (int y = BOOT_WORD_Y0; y <= BOOT_WORD_Y1; y++)
        boot_word_row(&img[y][BOOT_WORD_X0], y, ORANGE, BG,
            boot_logo_spans, COUNT(boot_logo_spans), first, colors, scale, fade);
    for (int y = BOOT_SUB_Y0; y <= BOOT_SUB_Y1; y++)
        boot_sub_row(&img[y][sub_x0], sub_x0, sub_x1, y, boot_anim_sub(ms), ORANGE, BG,
            boot_logo_spans, COUNT(boot_logo_spans), first, colors);
}

static void save(const char * dir, int ms)
{
    static uint8_t img[480][720];
    char path[512];
    frame(img, ms);
    snprintf(path, sizeof(path), "%s/anim_%04d.ppm", dir, ms);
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
            else if (c == WHITE) { rgb[0] = rgb[1] = rgb[2] = 255; }
            else { rgb[0] = rgb[1] = rgb[2] = (uint8_t)((c - 38) * 100 / 41 * 255 / 100); }
            fwrite(rgb, 1, 3, f);
        }
    fclose(f);
}

int main(int argc, char ** argv)
{
    static uint8_t img[480][720];

    /* the same set-up as boot_anim_setup() */
    for (int y = 0, s = 0; y <= 480; y++)
    {
        while (s < COUNT(boot_logo_spans) && boot_logo_spans[s].y < y) s++;
        first[y] = s;
    }
    for (int i = 0; i < COUNT(boot_logo_spans); i++)
        if (boot_logo_spans[i].y >= BOOT_SUB_Y0 && boot_logo_spans[i].y <= BOOT_SUB_Y1)
        {
            if (boot_logo_spans[i].x < sub_x0) sub_x0 = boot_logo_spans[i].x;
            if (boot_logo_spans[i].x + boot_logo_spans[i].width > sub_x1) sub_x1 = boot_logo_spans[i].x + boot_logo_spans[i].width;
        }
    CHECK(sub_x0 < sub_x1 && sub_x0 >= 0 && sub_x1 <= 720, "line under the wordmark not found (%d..%d)", sub_x0, sub_x1);

    /* the areas stay on the 720x480 canvas, clear of the bands and of each other */
    CHECK(BOOT_WORD_X0 >= 0 && BOOT_WORD_X0 + BOOT_WORD_W <= 720, "wordmark area is off the canvas sideways");
    CHECK(BOOT_WORD_Y0 >= 42 && BOOT_WORD_Y1 < BOOT_SUB_Y0 && BOOT_SUB_Y1 < 345, "animated rows overlap the bands, each other or the bottom strip");

    /* spans sorted by y (the row drawing relies on it); the word lies inside its area; the
     * animated rows hold nothing but the word and the line (the still drawing skips them) */
    for (int i = 1; i < COUNT(boot_logo_spans); i++)
        CHECK(boot_logo_spans[i].y >= boot_logo_spans[i - 1].y, "spans not sorted by y at %d", i);
    for (int i = 0; i < COUNT(boot_logo_spans); i++)
        if (boot_logo_spans[i].y >= BOOT_WORD_Y0 && boot_logo_spans[i].y <= BOOT_WORD_Y1)
            CHECK(boot_logo_spans[i].x >= BOOT_WORD_X0 && boot_logo_spans[i].x + boot_logo_spans[i].width <= BOOT_WORD_X0 + BOOT_WORD_W, "wordmark span %d outside its area", i);

    /* timeline: the word grows 85 % -> 100 % and fades in; then the line */
    int scale, fade, last_scale = 0, last_fade = -1;
    boot_anim_word(0, &scale, &fade);
    CHECK(fade == 0 && scale >= 860 && scale <= 880, "word starts invisible at 85 %% (%d, %d)", scale, fade);
    for (int ms = 0; ms <= 3000; ms += 10)
    {
        boot_anim_word(ms, &scale, &fade);
        CHECK(scale >= last_scale && fade >= last_fade, "word shrinks or dims at %d ms", ms);
        CHECK(scale <= 1024 && fade <= 256, "word over full size at %d ms", ms);
        last_scale = scale; last_fade = fade;
        if (ms >= BOOT_ANIM_WORD_MS) CHECK(scale == 1024 && fade == 256, "word not at full size at %d ms", ms);
        if (ms <= BOOT_ANIM_SUB_START) CHECK(boot_anim_sub(ms) == 0, "line shows too early (%d ms)", ms);
        if (ms >= BOOT_ANIM_END) CHECK(boot_anim_sub(ms) == 256, "line not full at %d ms", ms);
    }
    CHECK(BOOT_ANIM_END >= BOOT_ANIM_WORD_MS && BOOT_ANIM_END >= BOOT_ANIM_SUB_START + BOOT_ANIM_SUB_MS && BOOT_ANIM_END < 3000,
        "BOOT_ANIM_END must be after both and inside the 3 s splash");

    /* at the start nothing of the word or the line is drawn */
    frame(img, 0);
    for (int y = 0; y < 480; y++)
        if (in_anim_rows(y))
            for (int x = 0; x < 720; x++)
                CHECK(img[y][x] == BG, "pixel %d,%d drawn at 0 ms", x, y);

    /* once finished, the screen is exactly the still splash, pixel for pixel */
    {
        static uint8_t ref[480][720];
        memset(ref, BG, sizeof(ref));
        for (int i = 0; i < COUNT(boot_logo_spans); i++)
            for (int x = 0; x < boot_logo_spans[i].width; x++)
                ref[boot_logo_spans[i].y][boot_logo_spans[i].x + x] = colors[(boot_logo_spans[i].color - 26) & 7];
        frame(img, BOOT_ANIM_END);
        CHECK(!memcmp(img, ref, sizeof(ref)), "the finished animation differs from the still splash");
    }

    /* while growing, the word stays inside its final outline */
    for (int ms = 0; ms < BOOT_ANIM_WORD_MS; ms += 20)
    {
        frame(img, ms);
        for (int y = BOOT_WORD_Y0; y <= BOOT_WORD_Y1; y++)
            for (int x = 0; x < 720; x++)
                if (img[y][x] != BG)
                    CHECK(y >= 175 && y <= 249 && x >= 122 && x < 612, "grown word outside its outline at %d,%d (%d ms)", x, y, ms);
    }

    if (argc > 1)
    {
        int step = argc > 2 ? atoi(argv[2]) : 400;
        if (step < 10) step = 10;
        for (int ms = 0; ms <= 2000; ms += step)
            save(argv[1], ms);
    }

    printf("anim_tests: %d checks, %d failed\n", checks, failures);
    return failures != 0;
}
