/** \file
 * Playback gallery: the parts that do not touch the camera, so tests/thumb_tests.c can run
 * them on a computer.  mlv_play.c does the file reading, the screen and the keys.
 *
 * A thumbnail is made once per clip, from a frame about a second in (the first frames can
 * still be settling), and saved next to the clip as a small ".MTH" file, so the gallery fills
 * at once on later visits.  The clip itself is never changed.  The idea of building one
 * thumbnail from one decoded frame and keeping it beside the clip comes from Ozcan Celik's
 * Crop Mor3 mlv_play (GPL); the code here is FilmGate's own.
 */
#ifndef _MLV_PLAY_GALLERY_H_
#define _MLV_PLAY_GALLERY_H_

#include <stdint.h>

/* Stored thumbnail: twice the 220 x 124 cell of the 720 x 480 screen, so HDMI (about two
 * screen pixels per cell pixel) is sharp and the LCD gets a clean 2:1 reduction. */
#define GAL_TW      440
#define GAL_TH      248
#define GAL_THM_BYTES (GAL_TW * GAL_TH * 2)

#define GAL_FLAG_LJ92   1
#define GAL_FLAG_SOUND  2
#define GAL_FLAG_TC     4       /* one sound channel carries timecode (LTC) */

/* 2: timecode looked for (version 1 files are made again) */
#define GAL_THM_VERSION 2

/* .MTH file: this 64-byte header, then GAL_TW x GAL_TH UYVY (Canon's signed chroma) */
typedef struct
{
    char     magic[4];      /* "FGTH" */
    uint16_t version;       /* GAL_THM_VERSION */
    uint16_t hdr_size;      /* 64 */
    uint32_t mlv_size;      /* size and time of the .MLV it was made from: */
    uint32_t mlv_time;      /* a different clip of the same name gets a new thumbnail */
    uint16_t thumb_w;
    uint16_t thumb_h;
    uint16_t xres;          /* recorded size */
    uint16_t yres;
    uint8_t  xbin;          /* RAWC binning + skipping: 3 x 1 for 1x3 clips */
    uint8_t  ybin;
    uint8_t  bits;          /* bit depth it was shot at (10..14) */
    uint8_t  flags;         /* GAL_FLAG_* */
    uint32_t fps_nom;
    uint32_t fps_denom;
    uint32_t frames;        /* all chunks (.MLV, .M00, ...) */
    uint32_t chunks;
    uint32_t bytes_lo;      /* size of all chunks */
    uint32_t bytes_hi;
    uint8_t  reserved[12];
} __attribute__((packed)) gal_thm_hdr_t;

/* one raw sample at (x, y): 16 = plain 16-bit words (lossless decoder output), 10/12/14 =
 * Magic Lantern's packing (16-bit little-endian words, bits taken from the top down) */
static inline int gal_px(const uint8_t *frame, uint32_t pitch, int x, int y, int bpp)
{
    const uint16_t *row = (const uint16_t *)(frame + (uint32_t)y * pitch);

    if (bpp == 16)
    {
        return row[x];
    }

    uint32_t bit = (uint32_t)x * bpp;
    uint32_t w = bit >> 4;
    uint32_t off = bit & 15;
    uint32_t v = ((uint32_t)row[w] << 16) | row[w + 1];
    return (v >> (32 - bpp - off)) & ((1u << bpp) - 1);
}

/* 256 x log2(v) for v >= 1, good to about 1/100 of a stop */
static inline int gal_log2_256(uint32_t v)
{
    if (!v) return 0;
    int msb = 31;
    while (!(v >> msb)) msb--;
    uint32_t f = (msb >= 8) ? (v >> (msb - 8)) & 0xFF : (v << (8 - msb)) & 0xFF;
    return msb * 256 + (int)f + (int)(f * (256 - f) * 87 / 65536);
}

/* Tone curve, as Magic Lantern's own colour preview: the ten stops below white, then
 * gamma 2; red and blue one stop brighter (a rough daylight balance).
 * lut_* get 1024 entries; *div is the shift that brings (white - black) under 1024. */
static void gal_tone(int black, int white, uint8_t *lut_g, uint8_t *lut_rb, int *div)
{
    int range = white - black;
    int d = 0;

    if (range < 1) range = 1;
    while ((range >> d) >= 1024) d++;
    *div = d;

    int top = gal_log2_256(range);
    for (int i = 0; i < 1024; i++)
    {
        uint32_t v = ((uint32_t)i << d) + ((1u << d) >> 1);
        int ev = gal_log2_256(v ? v : 1) - top;           /* 0 at white, negative below */
        int g  = ev + 10 * 256;
        int rb = ev + 11 * 256;
        g  = (g  < 0) ? 0 : (g  > 2560) ? 2560 : g;
        rb = (rb < 0) ? 0 : (rb > 2560) ? 2560 : rb;
        g  = g  * 255 / 2560;
        rb = rb * 255 / 2560;
        lut_g[i]  = g  * g  / 255;
        lut_rb[i] = rb * rb / 255;
    }
}

/* Where the picture sits in a tw x th box: its shape after desqueeze, letterboxed or
 * pillarboxed, sizes and offsets even. */
static void gal_fit(int w, int h, int xbin, int ybin, int tw, int th, int *ox, int *oy, int *iw, int *ih)
{
    int64_t dw = (int64_t)w * (xbin > 0 ? xbin : 1);    /* displayed shape */
    int64_t dh = (int64_t)h * (ybin > 0 ? ybin : 1);
    int a, b;

    if (dw * th >= dh * tw)
    {
        a = tw;
        b = (int)((tw * dh + dw / 2) / dw);
    }
    else
    {
        b = th;
        a = (int)((th * dw + dh / 2) / dh);
    }
    a &= ~1; b &= ~1;
    if (a < 2) a = 2;
    if (b < 2) b = 2;
    if (a > tw) a = tw;
    if (b > th) b = th;
    *iw = a; *ih = b;
    *ox = ((tw - a) / 2) & ~1;
    *oy = ((th - b) / 2) & ~1;
}

static inline int gal_clamp(int v, int lo, int hi)
{
    return v < lo ? lo : v > hi ? hi : v;
}

/* Bayer frame (red at 0,0, as the rest of the player assumes) -> tw x th UYVY thumbnail,
 * black around the picture.  Each thumbnail pixel averages four 2x2 cells spread over its
 * footprint.  rec709: the camera's YUV matrix (EOS M: 0 = BT.601). */
static void gal_render(const uint8_t *frame, int w, int h, int bpp, int black, int white,
                       int xbin, int ybin, uint8_t *dst, int tw, int th, int rec709)
{
    static uint8_t lut_g[1024], lut_rb[1024];
    int div;
    gal_tone(black, white, lut_g, lut_rb, &div);
    int range = white - black;
    if (range < 1) range = 1;

    uint32_t pitch = (bpp == 16) ? (uint32_t)w * 2 : (uint32_t)w * bpp / 8;
    int ox, oy, iw, ih;
    gal_fit(w, h, xbin, ybin, tw, th, &ox, &oy, &iw, &ih);

    for (int i = 0; i < tw * th * 2; i++) dst[i] = 0;      /* Y 0, signed chroma 0: black */

    /* BT.601 or BT.709, as Magic Lantern's rgb2yuv422 */
    const int ky[3] = { rec709 ? 217 : 306, rec709 ? 732 : 601, rec709 ? 73 : 116 };
    const int ku[3] = { rec709 ? -117 : -172, rec709 ? -394 : -337, rec709 ? 512 : 509 };
    const int kv[3] = { rec709 ? 512 : 509, rec709 ? -465 : -427, rec709 ? -46 : -82 };

    for (int ty = 0; ty < ih; ty++)
    {
        int y0 = (int)((int64_t)ty * h / ih);
        int y1 = (int)((int64_t)(ty + 1) * h / ih);
        int ya = (y0 + (y1 - y0) / 4) & ~1;
        int yb = (y0 + (y1 - y0) * 3 / 4) & ~1;
        ya = gal_clamp(ya, 0, (h - 2) & ~1);
        yb = gal_clamp(yb, 0, (h - 2) & ~1);
        uint8_t *out = dst + ((oy + ty) * tw + ox) * 2;

        for (int tx = 0; tx < iw; tx += 2)
        {
            int Y[2], U = 0, V = 0;
            for (int k = 0; k < 2; k++)
            {
                int x0 = (int)((int64_t)(tx + k) * w / iw);
                int x1 = (int)((int64_t)(tx + k + 1) * w / iw);
                int xa = gal_clamp((x0 + (x1 - x0) / 4) & ~1, 0, (w - 2) & ~1);
                int xb = gal_clamp((x0 + (x1 - x0) * 3 / 4) & ~1, 0, (w - 2) & ~1);
                int r = 0, g = 0, b = 0;
                const int xs[2] = { xa, xb }, ys[2] = { ya, yb };
                for (int j = 0; j < 4; j++)
                {
                    int x = xs[j & 1], y = ys[j >> 1];
                    r += gal_px(frame, pitch, x, y, bpp);
                    g += gal_px(frame, pitch, x + 1, y, bpp) + gal_px(frame, pitch, x, y + 1, bpp);
                    b += gal_px(frame, pitch, x + 1, y + 1, bpp);
                }
                r = gal_clamp(r / 4 - black, 0, range) >> div;
                g = gal_clamp(g / 8 - black, 0, range) >> div;
                b = gal_clamp(b / 4 - black, 0, range) >> div;
                r = lut_rb[r > 1023 ? 1023 : r];
                g = lut_g [g > 1023 ? 1023 : g];
                b = lut_rb[b > 1023 ? 1023 : b];
                Y[k] = gal_clamp((ky[0] * r + ky[1] * g + ky[2] * b) / 1024, 0, 255);
                U += (ku[0] * r + ku[1] * g + ku[2] * b) / 1024;
                V += (kv[0] * r + kv[1] * g + kv[2] * b) / 1024;
            }
            out[tx * 2 + 0] = (uint8_t)(int8_t)gal_clamp(U / 2, -128, 127);
            out[tx * 2 + 1] = (uint8_t)Y[0];
            out[tx * 2 + 2] = (uint8_t)(int8_t)gal_clamp(V / 2, -128, 127);
            out[tx * 2 + 3] = (uint8_t)Y[1];
        }
    }
}

/* Which frame to make the thumbnail from: about a second in (24), or the middle of a
 * shorter clip.  frames = 0 (count unknown): 24 anyway (the scan stops at the clip's end). */
static inline uint32_t gal_thumb_frame(uint32_t frames)
{
    if (!frames) return 24;
    return frames > 48 ? 24 : frames / 2;
}

/* "0:42", "10:05", "1:02:03" */
static void gal_duration_text(char *out, int len, uint32_t seconds)
{
    uint32_t h = seconds / 3600, m = (seconds / 60) % 60, s = seconds % 60;
    if (h)
        snprintf(out, len, "%d:%02d:%02d", (int)h, (int)m, (int)s);
    else
        snprintf(out, len, "%d:%02d", (int)m, (int)s);
}

/* seconds of a clip from its frame count and rate (0 if either is unknown) */
static inline uint32_t gal_seconds(uint32_t frames, uint32_t nom, uint32_t denom)
{
    if (!frames || !nom || !denom) return 0;
    return (uint32_t)(((uint64_t)frames * denom + nom / 2) / nom);
}

/* roll total for the top line: "1 H 12 MIN", "42 MIN", "35 SEC" */
static void gal_total_text(char *out, int len, uint32_t seconds)
{
    uint32_t h = seconds / 3600, m = (seconds % 3600 + 30) / 60;
    if (m == 60) { h++; m = 0; }
    if (h)
        snprintf(out, len, "%d H %d MIN", (int)h, (int)m);
    else if (seconds >= 60)
        snprintf(out, len, "%d MIN", (int)m);
    else
        snprintf(out, len, "%d SEC", (int)seconds);
}

/* "43.6 GB", "850 MB" */
static void gal_size_text(char *out, int len, uint64_t bytes)
{
    uint32_t mb = (uint32_t)(bytes / 1000000);
    if (mb >= 950)
    {
        uint32_t tenths = (mb + 50) / 100;
        snprintf(out, len, "%d.%d GB", (int)(tenths / 10), (int)(tenths % 10));
    }
    else
        snprintf(out, len, "%d MB", (int)(mb ? mb : 1));
}

/* Pages of the gallery, oldest clip first and the newest last: the pages are counted back from the
 * newest, so the last page is always full and the newest clip sits in its last cell (bottom right).
 * The first page (the oldest clips) is the one that may be short, filled from its first cell.
 * n = clips, per = cells on a page. */
static inline int gal_short_by(int n, int per)   { return (per - n % per) % per; }
static inline int gal_page_of(int idx, int n, int per)   { return (idx + gal_short_by(n, per)) / per; }
static inline int gal_pages(int n, int per)      { return (n + per - 1) / per; }
static inline int gal_page_start(int page, int n, int per)
{
    if (page <= 0) return 0;
    int s = page * per - gal_short_by(n, per);
    return s < n ? s : n;
}
static inline int gal_page_end(int page, int n, int per)   { return gal_page_start(page + 1, n, per); }

/* the arrow keys on the grid (3 across): the clip to go to, or idx itself */
static inline int gal_step(int idx, int n, int per, int cols, int dx, int dy)
{
    if (n <= 0) return idx;
    if (dx) { int t = idx + dx; return (t >= 0 && t < n) ? t : idx; }
    int page = gal_page_of(idx, n, per), cell = idx - gal_page_start(page, n, per);
    int row = cell / cols, col = cell % cols, rows = per / cols;
    int r = row + dy, p = page;
    if (r < 0)      { p--; r = rows - 1; }
    if (r >= rows)  { p++; r = 0; }
    if (p < 0 || p >= gal_pages(n, per)) return idx;
    int s = gal_page_start(p, n, per), e = gal_page_end(p, n, per);
    if (s + r * cols >= e)
    {
        /* that row is empty (the short first page): going down, on to the next page's top row;
         * going up, the page's last row with clips */
        if (dy > 0)
        {
            if (p + 1 >= gal_pages(n, per)) return idx;
            p++; r = 0;
            s = gal_page_start(p, n, per); e = gal_page_end(p, n, per);
        }
        else
        {
            r = (e - s - 1) / cols;
        }
    }
    int t = s + r * cols + col;
    if (t >= e) t = e - 1;                  /* past the end of a short page: its last clip */
    return t;
}

#endif
