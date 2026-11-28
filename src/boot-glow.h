/** \file
 * Start-up screen animation: "FILMGATE" fades in and grows to its size, the line under it
 * fades in, then an orange glow behind the wordmark fades in and breathes.
 *
 * Only fixed palette entries are used (palette changes never reach HDMI), so the glow is
 * a soft cloud of orange dots on black (8x8 ordered dither): dense right round the letters,
 * thinning out to nothing.  The splash task makes it "breathe" by changing the density.
 *
 * Pure code without camera calls, so tests/glow_tests.c can run it on a computer.
 *   boot_glow_build()  once: the glow strength of every pixel of the glow box (needs
 *                      BOOT_GLOW_W * BOOT_GLOW_H bytes, ~85 KB)
 *   boot_glow_row()    every frame, per row: the finished row (glow + the wordmark, grown
 *                      and faded in, on top), so the screen is written once per pixel: no flicker
 *   boot_sub_row()     the same for the line under the wordmark (fades in after it)
 *   boot_glow_amp(), boot_anim_word(), boot_anim_sub()   the timeline below
 */
#ifndef _BOOT_GLOW_H_
#define _BOOT_GLOW_H_

/* the glow box (720x480 canvas).  The wordmark spans x 122..611, y 175..249. */
#define BOOT_GLOW_X0  84
#define BOOT_GLOW_Y0  138
#define BOOT_GLOW_W   568
#define BOOT_GLOW_H   150

#define BOOT_GLOW_TEXT_Y0  170     /* rows holding the wordmark (the glow follows its letters) */
#define BOOT_GLOW_TEXT_Y1  255

/* the soft oval behind the word: centre and radii */
#define BOOT_GLOW_CX  367
#define BOOT_GLOW_CY  212
#define BOOT_GLOW_RX  280
#define BOOT_GLOW_RY  72

#define BOOT_GLOW_HALO 60          /* % strength of the halo round the letters */
#define BOOT_GLOW_OVAL 20          /* % strength of the oval behind the word */
#define BOOT_GLOW_BLUR 7           /* box radius; three passes ~ a gaussian of 7.5 px */

static const uint8_t boot_glow_bayer[8][8] __attribute__((unused)) =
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

/* one-dimensional box blur of n values, 'step' apart, radius r (outside counts as 0) */
static inline void boot_glow_box(uint8_t * p, int n, int step, int r, uint8_t * tmp)
{
    int sum = 0;
    for (int i = 0; i < n; i++) tmp[i] = p[i * step];
    for (int i = 0; i < r && i < n; i++) sum += tmp[i];
    for (int i = 0; i < n; i++)
    {
        if (i + r < n) sum += tmp[i + r];
        if (i - r - 1 >= 0) sum -= tmp[i - r - 1];
        p[i * step] = (uint8_t)((sum + r) / (2 * r + 1));
    }
}

/* the glow strength of each pixel of the box, 0..255 (255 = 63/64 of the dots lit at full
 * breath).  spans: the splash's {y, x, width, colour} list sorted by y.  tmp: max(W, H) bytes. */
static inline void boot_glow_build(uint8_t * map, const struct boot_logo_span * spans, int n_spans, uint8_t * tmp)
{
    int W = BOOT_GLOW_W, H = BOOT_GLOW_H;

    /* 1. the wordmark's letters */
    for (int i = 0; i < W * H; i++) map[i] = 0;
    for (int i = 0; i < n_spans; i++)
    {
        int y = spans[i].y - BOOT_GLOW_Y0;
        if (spans[i].y < BOOT_GLOW_TEXT_Y0 || spans[i].y > BOOT_GLOW_TEXT_Y1 || y < 0 || y >= H) continue;
        for (int x = spans[i].x; x < spans[i].x + spans[i].width; x++)
            if (x >= BOOT_GLOW_X0 && x < BOOT_GLOW_X0 + W)
                map[y * W + x - BOOT_GLOW_X0] = 255;
    }

    /* 2. blurred: a halo that follows the letters */
    for (int pass = 0; pass < 3; pass++)
    {
        for (int y = 0; y < H; y++) boot_glow_box(map + y * W, W, 1, BOOT_GLOW_BLUR, tmp);
        for (int x = 0; x < W; x++) boot_glow_box(map + x, H, W, BOOT_GLOW_BLUR, tmp);
    }
    int peak = 1;
    for (int i = 0; i < W * H; i++) if (map[i] > peak) peak = map[i];

    /* 3. halo plus the soft oval; at most ~70 % of the dots lit, so the white letters stay readable */
    for (int y = 0; y < H; y++)
    {
        int ady = y + BOOT_GLOW_Y0 - BOOT_GLOW_CY; if (ady < 0) ady = -ady;
        int dyn = ady * 256 / BOOT_GLOW_RY;
        for (int x = 0; x < W; x++)
        {
            int adx = x + BOOT_GLOW_X0 - BOOT_GLOW_CX; if (adx < 0) adx = -adx;
            int dxn = adx * 256 / BOOT_GLOW_RX;
            int d2 = (dxn * dxn + dyn * dyn) >> 8;               /* 256 = the edge of the oval */
            int oval = d2 < 256 ? ((256 - d2) * (256 - d2)) >> 8 : 0;   /* 0..256 */

            int halo = map[y * W + x] * 256 / peak;              /* 0..256 */

            int f = (halo * BOOT_GLOW_HALO + oval * BOOT_GLOW_OVAL) / 100;
            f = f * 255 / 256;
            map[y * W + x] = (uint8_t)(f > 255 ? 255 : f);
        }
    }
}

/* ---- Timeline (ms from the start of the splash animation) ----
 *   0 .. 1000    "FILMGATE" fades in and grows from 85 % to its full size (both ease out)
 *   800 .. 1300  the line under it ("CROP MOOD . EOS M") fades in
 *   1200 ..      the glow fades in (0.8 s), then breathes
 * The splash stays up at least 3 s, so all of it is seen. */
#define BOOT_ANIM_WORD_MS   1000
#define BOOT_ANIM_SUB_START 800
#define BOOT_ANIM_SUB_MS    500
#define BOOT_ANIM_GLOW_START 1200
#define BOOT_ANIM_END       1300     /* word and line at their final look from here on */

/* the line under the wordmark (its rows; the x range is found from the spans) */
#define BOOT_SUB_Y0  296
#define BOOT_SUB_Y1  315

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

/* Glow strength: fades in over 0.8 s from BOOT_ANIM_GLOW_START, then swells between 60 %
 * and 100 % every 1.6 s. */
static inline int boot_glow_amp(int ms)
{
    static const uint8_t wave[32] = {
        255, 254, 246, 234, 219, 199, 177, 153, 128, 103, 79, 57, 37, 22, 10, 2,
        0, 2, 10, 22, 37, 57, 79, 103, 128, 153, 177, 199, 219, 234, 246, 254 };
    ms -= BOOT_ANIM_GLOW_START;
    if (ms < 0) return 0;
    int fade = ms >= 800 ? 256 : ms * 256 / 800;
    int breath = 154 + (102 * wave[(ms / 50) & 31] >> 8);       /* 154..255 */
    return fade * breath >> 8;                                   /* 0..255 */
}

/* A splash pixel faded: the span levels are 26..28 white edge ramp (35 / 70 / 100 % grey),
 * 29 orange, 30..31 dim text (25 / 60 %).  Greys fade along the fixed grey ramp; orange cannot,
 * so it is thinned out with the dither instead.  Returns -1 for "background here". */
static inline int boot_anim_pixel(int level, int fade, int x, int y, const uint8_t * colors, uint8_t orange)
{
    static const uint8_t pct[8] = { 35, 70, 100, 0, 25, 60, 100, 100 };
    int i = (level - 26) & 7;
    if (fade >= 256) return colors[i];
    if (i == 3)
        return boot_glow_bayer[y & 7][x & 7] < (fade >> 2) ? orange : -1;
    int p = pct[i] * fade >> 8;
    if (p < 4) return -1;
    return p >= 100 ? colors[i] : COLOR_GRAY(p);
}

/* One finished row y of the glow box (BOOT_GLOW_Y0 .. +H-1), x from BOOT_GLOW_X0, BOOT_GLOW_W
 * pixels: orange dots where the glow is strong enough (none without a map), background
 * elsewhere, then the wordmark scaled (1/1024) and faded (0..256) round its centre on top.
 * first[y]: index of the first span with that y or later, for y 0..480 (spans sorted by y). */
static inline void boot_glow_row(uint8_t * out, const uint8_t * map, int y, int amp,
    uint8_t orange, uint8_t bg, const struct boot_logo_span * spans, int n_spans,
    const uint16_t * first, const uint8_t * colors, int scale, int fade)
{
    const uint8_t * b = boot_glow_bayer[y & 7];
    if (map && amp > 0)
    {
        const uint8_t * m = map + (y - BOOT_GLOW_Y0) * BOOT_GLOW_W;
        for (int i = 0; i < BOOT_GLOW_W; i++)
        {
            int lv = (m[i] * amp) >> 10;                         /* 0..63 */
            out[i] = b[(i + BOOT_GLOW_X0) & 7] < lv ? orange : bg;
        }
    }
    else
    {
        for (int i = 0; i < BOOT_GLOW_W; i++) out[i] = bg;
    }

    if (fade <= 0 || scale <= 0) return;

    /* the source row this screen row shows (nearest), within the wordmark rows */
    int dy = y - BOOT_GLOW_CY;
    int sy = BOOT_GLOW_CY + (dy >= 0 ? (dy * 1024 + scale / 2) / scale : -((-dy * 1024 + scale / 2) / scale));
    if (sy < BOOT_GLOW_TEXT_Y0 || sy > BOOT_GLOW_TEXT_Y1) return;

    for (int s = first[sy]; s < n_spans && spans[s].y == sy; s++)
    {
        int x0 = BOOT_GLOW_CX + (((spans[s].x - BOOT_GLOW_CX) * scale + 512) >> 10);
        int x1 = BOOT_GLOW_CX + (((spans[s].x + spans[s].width - BOOT_GLOW_CX) * scale + 512) >> 10);
        if (x1 <= x0) x1 = x0 + 1;
        if (x0 < BOOT_GLOW_X0) x0 = BOOT_GLOW_X0;
        if (x1 > BOOT_GLOW_X0 + BOOT_GLOW_W) x1 = BOOT_GLOW_X0 + BOOT_GLOW_W;
        for (int x = x0; x < x1; x++)
        {
            int c = boot_anim_pixel(spans[s].color, fade, x, y, colors, orange);
            if (c >= 0) out[x - BOOT_GLOW_X0] = (uint8_t) c;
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
