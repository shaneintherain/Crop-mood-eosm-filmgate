/* Playback gallery thumbnails (modules/mlv_play/gallery.h): raw unpacking, picture shape,
 * tone, and the text helpers.   Run by tests/run.sh */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../modules/mlv_play/gallery.h"

static int fails = 0;
#define CHECK(c, ...) do { if (!(c)) { printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); fails++; } } while (0)

/* Magic Lantern packing, written independently of gal_px: each sample's bits go into a
 * stream of 16-bit little-endian words, most significant bit first */
static void pack(uint8_t *dst, const int *vals, int n, int bpp)
{
    uint16_t *w = (uint16_t *)dst;
    memset(dst, 0, (n * bpp + 31) / 16 * 2 + 4);
    for (int i = 0; i < n; i++)
        for (int b = 0; b < bpp; b++)
        {
            int bit = i * bpp + b;                          /* stream position */
            int v = (vals[i] >> (bpp - 1 - b)) & 1;          /* msb first */
            w[bit / 16] |= v << (15 - bit % 16);
        }
}

static void test_unpack(void)
{
    for (int bpp = 10; bpp <= 14; bpp += 2)
    {
        int n = 64;
        int vals[64];
        uint8_t buf[256];
        for (int i = 0; i < n; i++) vals[i] = (i * 2654435761u >> 7) & ((1 << bpp) - 1);
        pack(buf, vals, n, bpp);
        for (int i = 0; i < n - 1; i++)
            CHECK(gal_px(buf, 0, i, 0, bpp) == vals[i], "bpp %d px %d: %d != %d", bpp, i, gal_px(buf, 0, i, 0, bpp), vals[i]);
    }
    /* Magic Lantern's 14-bit pixblock: a = top 14 bits of the first word */
    uint8_t b2[8] = { 0 };
    ((uint16_t *)b2)[0] = (0x1234 << 2) | 0x2;
    CHECK(gal_px(b2, 0, 0, 0, 14) == 0x1234, "14-bit pixblock a");
}

static void test_fit(void)
{
    int ox, oy, iw, ih;
    gal_fit(1736, 976, 1, 1, GAL_TW, GAL_TH, &ox, &oy, &iw, &ih);          /* 16:9 fills */
    CHECK(iw == 440 && ih == 246 && ox == 0 && oy == 0, "16:9 %d x %d at %d,%d", iw, ih, ox, oy);   /* 1.779:1 is a hair wider than 440 x 248 */
    gal_fit(2832, 1204, 1, 1, GAL_TW, GAL_TH, &ox, &oy, &iw, &ih);         /* 2.35:1 letterbox */
    CHECK(iw == 440 && ih == 186 && oy == 30, "2.35 %d x %d at %d", iw, ih, oy);
    gal_fit(1736, 2214, 3, 1, GAL_TW, GAL_TH, &ox, &oy, &iw, &ih);         /* 1x3: 5208 x 2214 */
    CHECK(iw == 440 && ih == 186, "1x3 desqueezed %d x %d", iw, ih);
    gal_fit(968, 1720, 3, 1, GAL_TW, GAL_TH, &ox, &oy, &iw, &ih);          /* S16 Actual 1.69:1 */
    CHECK(ih == 248 && iw == 418 && ox == 10, "S16 Actual %d x %d at %d", iw, ih, ox);
    gal_fit(832, 624, 1, 1, GAL_TW, GAL_TH, &ox, &oy, &iw, &ih);           /* 4:3 pillarbox */
    CHECK(ih == 248 && iw == 330, "4:3 %d", iw);
    gal_fit(1736, 1160, 3, 3, GAL_TW, GAL_TH, &ox, &oy, &iw, &ih);         /* 3x3: no change of shape */
    CHECK(ih == 248 && iw == 370, "3x3 3:2 %d", iw);
}

/* a frame with a bright left half, rendered from 16-bit and from 14-bit packed: same picture */
static void test_render(void)
{
    int w = 256, h = 108, bpp = 14;
    int black = 2048, white = 15000;
    uint16_t *f16 = calloc(w * h, 2);
    uint8_t *f14 = calloc(w * h * 2 + 8, 1);
    int *row = malloc(w * sizeof(int));
    for (int y = 0; y < h; y++)
    {
        for (int x = 0; x < w; x++)
            row[x] = (x < w / 2) ? 9000 + (x & 1) * 300 : 2300;    /* 1.8 / 5.7 stops under white */
        for (int x = 0; x < w; x++) f16[y * w + x] = row[x] * 4;
        pack(f14 + y * (w * bpp / 8), row, w, bpp);
    }
    uint8_t *a = malloc(GAL_THM_BYTES), *b = malloc(GAL_THM_BYTES);
    gal_render((uint8_t *)f16, w, h, 16, black * 4, white * 4, 1, 1, a, GAL_TW, GAL_TH, 0);
    gal_render(f14, w, h, 14, black, white, 1, 1, b, GAL_TW, GAL_TH, 0);
    int diff = 0;
    for (int i = 0; i < GAL_THM_BYTES; i++)
    {
        int d = (int)(int8_t)a[i] - (int)(int8_t)b[i];
        if (i % 2) d = a[i] - b[i];
        if (d < 0) d = -d;
        if (d > diff) diff = d;
    }
    CHECK(diff <= 2, "16-bit and packed 14-bit renders differ by %d", diff);

    /* 256 x 108 = 2.37:1 -> 440 x 186, black bands of 30 lines above and below */
    int oy = 30;
    CHECK(a[1] == 0 && a[((oy - 1) * GAL_TW) * 2 + 1] == 0, "band above not black");
    int yl = a[((oy + 50) * GAL_TW + 40) * 2 + 1];     /* left: bright */
    int yr = a[((oy + 50) * GAL_TW + 400) * 2 + 1];    /* right: dark */
    CHECK(yl > 180 && yr < 80 && yl > yr + 120, "bright %d dark %d", yl, yr);
    free(f16); free(f14); free(row); free(a); free(b);
}

static void test_tone(void)
{
    uint8_t g[1024], rb[1024];
    int div;
    gal_tone(2048, 15000, g, rb, &div);
    CHECK(div == 4, "div %d", div);
    CHECK(g[0] == 0 && g[1023] >= 250, "ends %d %d", g[0], g[1023]);
    for (int i = 1; i < 1024; i++) CHECK(g[i] >= g[i - 1], "tone not rising at %d", i);
    CHECK(rb[300] > g[300], "red/blue one stop brighter");
    CHECK(gal_log2_256(1) == 0 && gal_log2_256(1024) == 2560, "log2");
    int e = gal_log2_256(3) - 406;                    /* log2(3) = 1.585 -> 405.7 */
    CHECK(e >= -3 && e <= 3, "log2(3) off by %d", e);
}

static void test_text(void)
{
    char s[32];
    gal_duration_text(s, sizeof(s), 42);    CHECK(!strcmp(s, "0:42"), "%s", s);
    gal_duration_text(s, sizeof(s), 605);   CHECK(!strcmp(s, "10:05"), "%s", s);
    gal_duration_text(s, sizeof(s), 3723);  CHECK(!strcmp(s, "1:02:03"), "%s", s);
    gal_total_text(s, sizeof(s), 4320);     CHECK(!strcmp(s, "1 H 12 MIN"), "%s", s);
    gal_total_text(s, sizeof(s), 3599);     CHECK(!strcmp(s, "1 H 0 MIN"), "%s", s);
    gal_total_text(s, sizeof(s), 2520);     CHECK(!strcmp(s, "42 MIN"), "%s", s);
    gal_total_text(s, sizeof(s), 35);       CHECK(!strcmp(s, "35 SEC"), "%s", s);
    gal_size_text(s, sizeof(s), 43600000000ull); CHECK(!strcmp(s, "43.6 GB"), "%s", s);
    gal_size_text(s, sizeof(s), 43960000000ull); CHECK(!strcmp(s, "44.0 GB"), "%s", s);
    gal_size_text(s, sizeof(s), 850000000ull);   CHECK(!strcmp(s, "850 MB"), "%s", s);
    gal_size_text(s, sizeof(s), 990000000ull);   CHECK(!strcmp(s, "1.0 GB"), "%s", s);
    CHECK(gal_seconds(14383, 24000, 1001) == 600, "%d", gal_seconds(14383, 24000, 1001));
    CHECK(gal_seconds(0, 24000, 1001) == 0, "unknown count");
    CHECK(gal_thumb_frame(1467) == 24 && gal_thumb_frame(30) == 15 && gal_thumb_frame(0) == 24, "thumb frame");
    CHECK(sizeof(gal_thm_hdr_t) == 64, "header %d bytes", (int)sizeof(gal_thm_hdr_t));
}

/* V10: oldest first, newest last; pages counted back from the newest (bottom right), the first
 * page the short one */
static void test_pages(void)
{
    /* 9 clips: page 1 holds 0-2, page 2 holds 3-8; the newest (8) is the last cell of page 2 */
    CHECK(gal_pages(9, 6) == 2, "9 clips: 2 pages");
    CHECK(gal_page_of(8, 9, 6) == 1 && gal_page_start(1, 9, 6) == 3 && gal_page_end(1, 9, 6) == 9, "9: last page 3-8");
    CHECK(8 - gal_page_start(gal_page_of(8, 9, 6), 9, 6) == 5, "9: newest in cell 6 (bottom right)");
    CHECK(gal_page_of(2, 9, 6) == 0 && gal_page_start(0, 9, 6) == 0 && gal_page_end(0, 9, 6) == 3, "9: first page 0-2");
    /* 6 and 12: all pages full; 4: one short page, newest in cell 4 */
    CHECK(gal_pages(6, 6) == 1 && gal_page_end(0, 6, 6) == 6, "6: one full page");
    CHECK(gal_page_of(5, 12, 6) == 0 && gal_page_of(6, 12, 6) == 1, "12: two full pages");
    CHECK(gal_pages(4, 6) == 1 && gal_page_end(0, 4, 6) == 4, "4: one page");
    CHECK(gal_pages(1, 6) == 1 && gal_page_of(0, 1, 6) == 0, "1 clip");
    for (int n = 1; n <= 40; n++)
    {
        int last = gal_pages(n, 6) - 1;
        CHECK(n < 6 || gal_page_end(last, n, 6) - gal_page_start(last, n, 6) == 6, "n %d: last page full", n);
        for (int i = 0; i < n; i++)
        {
            int p = gal_page_of(i, n, 6);
            CHECK(i >= gal_page_start(p, n, 6) && i < gal_page_end(p, n, 6), "n %d: clip %d on its page", n, i);
        }
    }

    /* keys on 9 clips: page 1 = [0 1 2 / - - -], page 2 = [3 4 5 / 6 7 8] */
    CHECK(gal_step(8, 9, 6, 3, 1, 0) == 8, "right at the newest: stays");
    CHECK(gal_step(3, 9, 6, 3, -1, 0) == 2, "left from 3: to the first page");
    CHECK(gal_step(7, 9, 6, 3, 0, -1) == 4, "up within a page");
    CHECK(gal_step(4, 9, 6, 3, 0, -1) == 1, "up off the top of page 2: page 1's top row (its bottom row is empty)");
    CHECK(gal_step(2, 7, 6, 3, 0, -1) == 0, "7 clips: up from page 2 to page 1's only clip");
    CHECK(gal_step(1, 9, 6, 3, 0, 1) == 4, "down from page 1 top row (bottom row empty): page 2 top row");
    CHECK(gal_step(0, 9, 6, 3, 0, -1) == 0, "up at the oldest: stays");
    CHECK(gal_step(7, 9, 6, 3, 0, 1) == 7, "down at the last page's bottom: stays");
}

int main(void)
{
    test_unpack();
    test_fit();
    test_render();
    test_tone();
    test_text();
    test_pages();
    if (fails) { printf("%d thumbnail test(s) failed\n", fails); return 1; }
    printf("thumbnail tests passed\n");
    return 0;
}
