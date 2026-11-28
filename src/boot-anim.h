/** \file
 * Start-up screen animation: "FILMGATE" fades in and grows to its size, then the line under
 * it ("CROP MOOD . EOS M") fades in.
 *
 * Only fixed palette entries are used (palette changes never reach HDMI): the greys fade
 * along the fixed grey ramp; the orange dot cannot, so it fills in through an 8x8 dither.
 *
 * Pure code without camera calls, so tests/anim_tests.c can run it on a computer.
 *   boot_word_row()   one finished row of the wordmark area (background, then the letters
 *                     grown and faded), so the screen is written once per pixel: no flicker
 *   boot_sub_row()    the same for the line under the wordmark
 *   boot_anim_word(), boot_anim_sub()   the timeline below
 */
#ifndef _BOOT_ANIM_H_
#define _BOOT_ANIM_H_

/* ---- Timeline (ms from the start of the splash animation) ----
 *   0 .. 1000    "FILMGATE" fades in and grows from 85 % to its full size (both ease out)
 *   800 .. 1300  the line under it fades in
 * The splash stays up at least 3 s, so all of it is seen. */
#define BOOT_ANIM_WORD_MS   1000
#define BOOT_ANIM_SUB_START 800
#define BOOT_ANIM_SUB_MS    500
#define BOOT_ANIM_END       1300     /* word and line at their final look from here on */

/* the wordmark area (720x480 canvas): the word spans x 122..611, y 175..249 */
#define BOOT_WORD_X0  84
#define BOOT_WORD_W   568
#define BOOT_WORD_Y0  170
#define BOOT_WORD_Y1  255
#define BOOT_WORD_CX  367            /* it grows round its centre */
#define BOOT_WORD_CY  212

/* the line under the wordmark (its rows; the x range is found from the spans) */
#define BOOT_SUB_Y0  296
#define BOOT_SUB_Y1  315

static const uint8_t boot_anim_bayer[8][8] __attribute__((unused)) =
{
    {  0, 32,  8, 40,  2, 34, 10, 42 },
    { 48, 16, 56, 24, 50, 18, 58, 26 },
    { 12, 44,  4, 36, 14, 46,  6, 38 },
    { 60, 28, 52, 20, 62, 30, 54, 22 },
    {  3, 35, 11, 43,  1, 33,  9, 41 },
    { 51, 19, 59, 27, 49, 17, 57, 25 },
    { 15, 47,  7, 39, 13, 45,  5, 37 },
    { 63, 31, 55, 23, 61, 29, 53, 21 },
};

/* ease-out of p = 0..256: 1 - (1 - p)^3 (cubic = 1) or 1 - (1 - p)^2 */
static inline int boot_anim_ease(int p, int cubic)
{
    if (p <= 0) return 0;
    if (p >= 256) return 256;
    int q = 256 - p;
    int q2 = q * q >> 8;
    return 256 - (cubic ? q2 * q >> 8 : q2);
}

/* the wordmark at time ms: *scale in 1/1024 (870..1024), *fade 0..256 */
static inline void boot_anim_word(int ms, int * scale, int * fade)
{
    int p = ms <= 0 ? 0 : ms >= BOOT_ANIM_WORD_MS ? 256 : ms * 256 / BOOT_ANIM_WORD_MS;
    *scale = 870 + (154 * boot_anim_ease(p, 1) >> 8);     /* 0.85 .. 1.00 */
    *fade = boot_anim_ease(p, 0);
}

/* the line under it: 0..256 */
static inline int boot_anim_sub(int ms)
{
    int t = ms - BOOT_ANIM_SUB_START;
    return t <= 0 ? 0 : t >= BOOT_ANIM_SUB_MS ? 256 : t * 256 / BOOT_ANIM_SUB_MS;
}

/* A splash pixel faded: the span levels are 26..28 white edge ramp (35 / 70 / 100 % grey),
 * 29 orange, 30..31 dim text (25 / 60 %).  Returns -1 for "background here". */
static inline int boot_anim_pixel(int level, int fade, int x, int y, const uint8_t * colors, uint8_t orange)
{
    static const uint8_t pct[8] = { 35, 70, 100, 0, 25, 60, 100, 100 };
    int i = (level - 26) & 7;
    if (fade >= 256) return colors[i];
    if (i == 3)
        return boot_anim_bayer[y & 7][x & 7] < (fade >> 2) ? orange : -1;
    int p = pct[i] * fade >> 8;
    if (p < 4) return -1;
    return p >= 100 ? colors[i] : COLOR_GRAY(p);
}

/* One finished row y (BOOT_WORD_Y0..BOOT_WORD_Y1) of the wordmark area, BOOT_WORD_W pixels from
 * BOOT_WORD_X0: background, then the wordmark scaled (1/1024) and faded (0..256) round its centre.
 * first[y]: index of the first span with that y or later, for y 0..480 (spans sorted by y). */
static inline void boot_word_row(uint8_t * out, int y, uint8_t orange, uint8_t bg,
    const struct boot_logo_span * spans, int n_spans, const uint16_t * first,
    const uint8_t * colors, int scale, int fade)
{
    for (int i = 0; i < BOOT_WORD_W; i++) out[i] = bg;
    if (fade <= 0 || scale <= 0) return;

    /* the source row this screen row shows (nearest), within the wordmark rows */
    int dy = y - BOOT_WORD_CY;
    int sy = BOOT_WORD_CY + (dy >= 0 ? (dy * 1024 + scale / 2) / scale : -((-dy * 1024 + scale / 2) / scale));
    if (sy < BOOT_WORD_Y0 || sy > BOOT_WORD_Y1) return;

    for (int s = first[sy]; s < n_spans && spans[s].y == sy; s++)
    {
        int x0 = BOOT_WORD_CX + (((spans[s].x - BOOT_WORD_CX) * scale + 512) >> 10);
        int x1 = BOOT_WORD_CX + (((spans[s].x + spans[s].width - BOOT_WORD_CX) * scale + 512) >> 10);
        if (x1 <= x0) x1 = x0 + 1;
        if (x0 < BOOT_WORD_X0) x0 = BOOT_WORD_X0;
        if (x1 > BOOT_WORD_X0 + BOOT_WORD_W) x1 = BOOT_WORD_X0 + BOOT_WORD_W;
        for (int x = x0; x < x1; x++)
        {
            int c = boot_anim_pixel(spans[s].color, fade, x, y, colors, orange);
            if (c >= 0) out[x - BOOT_WORD_X0] = (uint8_t) c;
        }
    }
}

/* One row y (BOOT_SUB_Y0..BOOT_SUB_Y1) of the line under the wordmark, x0..x1-1 into out:
 * background, then its spans faded (0..256). */
static inline void boot_sub_row(uint8_t * out, int x0, int x1, int y, int fade,
    uint8_t orange, uint8_t bg, const struct boot_logo_span * spans, int n_spans,
    const uint16_t * first, const uint8_t * colors)
{
    for (int x = x0; x < x1; x++) out[x - x0] = bg;
    if (fade <= 0) return;
    for (int s = first[y]; s < n_spans && spans[s].y == y; s++)
        for (int x = spans[s].x; x < spans[s].x + spans[s].width; x++)
            if (x >= x0 && x < x1)
            {
                int c = boot_anim_pixel(spans[s].color, fade, x, y, colors, orange);
                if (c >= 0) out[x - x0] = (uint8_t) c;
            }
}

#endif
