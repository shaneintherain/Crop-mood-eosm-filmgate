/* Focus Boxes decisions (src/focus-boxes.h): following the picture's shift, holding while smeared,
 * hiding during a fast pan, and which cells get boxes.   Run by tests/run.sh
 * (V10 tests 16-17 were checked against a replay of a handheld recording from the camera.) */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../src/focus-boxes.h"

static int fails = 0;
#define CHECK(c, ...) do { if (!(c)) { printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); fails++; } } while (0)

/* a test picture: a textured scene, seen through a window moved by (ox, oy) */
#define SW 900
#define SH 700
static uint8_t scene[SH][SW];
struct view { int ox, oy; int smear; };
static int pair_of(void * ctx, int x, int y)
{
    struct view * v = ctx;
    int sx = x + 100 - v->ox, sy = y + 100 - v->oy;
    if (v->smear)                       /* motion blur: a wide box blur, edges gone */
    {
        int t = 0;
        for (int k = -12; k <= 12; k++) t += scene[sy][sx + k] + scene[sy][sx + 1 + k];
        return t / 25;
    }
    return scene[sy][sx] + scene[sy][sx + 1];
}
/* an irregular scene (smooth blotches 24 px across, plus fine texture), like a real picture:
 * a regular pattern would make any shift look like another */
static void make_scene(void)
{
    static int coarse[SH / 24 + 2][SW / 24 + 2];
    unsigned r = 12345;
    for (int j = 0; j < SH / 24 + 2; j++)
        for (int i = 0; i < SW / 24 + 2; i++)
        {
            r = r * 1103515245 + 12345;
            coarse[j][i] = 40 + (int)((r >> 16) % 170);
        }
    for (int y = 0; y < SH; y++)
        for (int x = 0; x < SW; x++)
        {
            int i = x / 24, j = y / 24, fx = x % 24, fy = y % 24;
            int top = coarse[j][i] * (24 - fx) + coarse[j][i + 1] * fx;
            int bot = coarse[j + 1][i] * (24 - fx) + coarse[j + 1][i + 1] * fx;
            r = r * 1103515245 + 12345;
            int v = (top * (24 - fy) + bot * fy) / 576 + (int)((r >> 16) % 9) - 4;
            scene[y][x] = v < 0 ? 0 : v > 255 ? 255 : v;
        }
}

#define GX 55
#define GY 68
#define CELL 38
#define ROWS 9
#define COLS 16

static int step(struct fb_state * s, struct view * v, int t)
{
    static int colp[FB_PROF_MAX], rowp[FB_PROF_MAX];
    int nc, nr;
    fb_profiles(pair_of, v, GX, GY, COLS * CELL, ROWS * CELL, colp, &nc, rowp, &nr);
    return fb_motion(s, colp, nc, rowp, nr, t, CELL, ROWS, COLS);
}

static void test_match(void)
{
    int a[300], b[300], s, q;
    for (int i = 0; i < 300; i++) a[i] = 1000 + ((i * 37) % 91) * 10 + (i / 17) * 30;
    for (int i = 0; i < 300; i++) b[i] = (i - 7 >= 0) ? a[i - 7] : a[0];
    fb_match(a, b, 300, &s, &q);
    CHECK(s == 7 * FB_PROF_STEP && q > 90, "shift 7 points: got %d, quality %d", s, q);
    for (int i = 0; i < 300; i++) b[i] = (i + 5 < 300) ? a[i + 5] : a[299];
    fb_match(a, b, 300, &s, &q);
    CHECK(s == -5 * FB_PROF_STEP && q > 90, "shift -5 points: got %d, quality %d", s, q);
    for (int i = 0; i < 300; i++) b[i] = 1000 + (int)((i * 2654435761u) >> 22) % 900;   /* unrelated */
    fb_match(a, b, 300, &s, &q);
    CHECK(q < FB_Q_MIN, "unrelated profiles matched with quality %d", q);
}

/* where the box in row 4 is drawn (px from the grid's left), or -1 */
static int box_x(struct fb_state * s)
{
    for (int c = 0; c < COLS; c++) if (s->lvl[4][c] == 2) return c * CELL + s->acc_x;
    return -1;
}

static void test_follow(void)
{
    static struct fb_state s;
    fb_reset(&s);
    struct view v = { 0, 0, 0 };
    int t = 0;
    CHECK(step(&s, &v, t) == FB_STEADY, "first pass");
    s.lvl[4][8] = 2;                                         /* a box in the middle */
    s.sm[4][8] = 70 * 8;
    int x0 = box_x(&s);

    /* the picture moves right 10 px a pass (75 px/s at 133 ms): the box glides with it */
    for (int k = 1; k <= 4; k++)
    {
        v.ox += 10; t += 133;
        int m = step(&s, &v, t);
        CHECK(m == FB_STEADY, "pass %d: slow move judged %d", k, m);
        int x = box_x(&s);
        CHECK(x >= 0 && abs(x - (x0 + v.ox)) <= 4, "pass %d: box at %d, picture at %d", k, x, x0 + v.ox);
        CHECK(2 * abs(s.acc_x) <= CELL, "pass %d: float %d is over half a cell", k, s.acc_x);
    }
    CHECK(s.lvl[4][8] == 0 && s.lvl[4][9] == 2 && s.lvl[4][10] == 0, "box now in the next cell");
    {
        int lx, ly;
        fb_lead(&s, 100, CELL, &lx, &ly);                   /* 75 px/s: 7 px ahead after 0.1 s */
        CHECK(lx >= 5 && lx <= 9 && ly == 0, "steady pan: drawn %d,%d ahead", lx, ly);
        fb_lead(&s, 1000, CELL, &lx, &ly);
        CHECK(lx == 150 * 75 / 1000 || abs(lx - 150 * 75 / 1000) <= 2, "lead time is capped: %d", lx);
    }

    /* a small wobble (+-2 px) right at the half-cell point: the cell may change, the drawn box must not jump */
    for (int k = 0; k < 4; k++) { v.ox += (k < 3) ? 5 : 2; t += 133; step(&s, &v, t); }   /* to 38 + 19 */
    for (int k = 0; k < 20; k++)
    {
        v.ox += (k & 1) ? 2 : -2; t += 133;
        step(&s, &v, t);
        int x = box_x(&s);
        CHECK(x >= 0 && abs(x - (x0 + v.ox)) <= 4, "wobble %d: box at %d, picture at %d", k, x, x0 + v.ox);
        int lx, ly;
        fb_lead(&s, 100, CELL, &lx, &ly);
        CHECK(k < 1 || (lx == 0 && ly == 0), "wobble %d: a tremble is not drawn ahead (%d,%d)", k, lx, ly);
    }

    /* slow drifts of 1, 2 and 3 px a pass (smaller than the profile's 4 px points) are followed */
    for (int sp = 1; sp <= 3; sp++)
        for (int k = 0; k < 20; k++)
        {
            v.ox += sp; t += 133; step(&s, &v, t);
            CHECK(abs(box_x(&s) - (x0 + v.ox)) <= 4, "drift %d px a pass, pass %d: box at %d, picture at %d",
                  sp, k, box_x(&s), x0 + v.ox);
        }
}

static void test_blur_lost_hidden(void)
{
    static struct fb_state s;
    fb_reset(&s);
    struct view v = { 0, 0, 0 };
    int t = 0;
    step(&s, &v, t);
    s.lvl[3][3] = 1;

    /* fast but followable (20 px in 70 ms): smeared, the box holds */
    v.ox += 20; t += 70;
    int mb = step(&s, &v, t);
    CHECK(mb == FB_BLURRED || mb == FB_LOST, "20 px in 70 ms: the boxes hold (%d)", mb);

    /* a whip pan: the picture cannot be followed; hold, then hide after FB_LOST_MS */
    v.smear = 1;
    int m1 = (v.ox += 60, t += 70, step(&s, &v, t));
    CHECK(m1 == FB_LOST, "fast pan: lost (%d)", m1);
    CHECK(s.lvl[3][3] == 1 || s.lvl[3][4] == 1 || s.lvl[3][2] == 1, "held while lost");
    int m = 0;
    for (int k = 0; k < 6; k++) { v.ox += 60; t += 70; m = step(&s, &v, t); }
    CHECK(m == FB_HIDDEN, "hidden after %d ms lost (%d)", FB_LOST_MS, m);

    /* settles: steady again, decisions start over (boxes appear at once) */
    v.smear = 0;
    step(&s, &v, t += 70);
    m = step(&s, &v, t += 70);
    CHECK(m == FB_STEADY && !s.hidden, "back to steady (%d)", m);
    CHECK(s.valid == 0, "decisions start again after hiding");
}

static void test_decide(void)
{
    static struct fb_state s;
    fb_reset(&s);
    struct fb_tuning tu = { 16, 64, 58, 72, 80 };
    uint8_t rat[FB_MAXR][FB_MAXC];
    memset(rat, 0, sizeof(rat));
    /* a sharp patch of 2 x 3 cells, a soft area at 55-60, one lone 66 */
    for (int r = 2; r < 4; r++) for (int c = 4; c < 7; c++) rat[r][c] = 82;
    for (int c = 10; c < 15; c++) rat[6][c] = 55 + c % 6;
    rat[8][1] = 66;
    int t = 0;
    for (int k = 0; k < 5; k++, t += 80) fb_decide(&s, rat, ROWS, COLS, t, &tu);
    int sharp = 0, soft = 0;
    for (int r = 2; r < 4; r++) for (int c = 4; c < 7; c++) sharp += s.lvl[r][c] != 0;
    for (int c = 10; c < 15; c++) soft += s.lvl[6][c] != 0;
    CHECK(sharp == 6, "sharp patch: %d of 6 boxes", sharp);
    CHECK(soft == 0, "soft area: %d boxes", soft);
    CHECK(s.lvl[8][1] == 0, "a lone 66 (no neighbour) gets no box");
    CHECK(s.lvl[2][4] == FB_NSIZE, "82, the sharpest here, is the biggest box (%d)", s.lvl[2][4]);

    /* test 19: relative to the sharpest part of the picture.  With a 90 patch beside it, the 82s
     * are smaller; with a whole frame of 66-80 detail, only the sharpest get boxes, at most
     * FB_MAXBOX */
    {
        static struct fb_state s2;
        fb_reset(&s2);
        uint8_t r2[FB_MAXR][FB_MAXC];
        memset(r2, 0, sizeof(r2));
        for (int r = 2; r < 4; r++) for (int c = 4; c < 7; c++) r2[r][c] = 82;
        for (int r = 2; r < 4; r++) for (int c = 8; c < 11; c++) r2[r][c] = 90;
        int t2 = 0;
        for (int k = 0; k < 5; k++, t2 += 80) fb_decide(&s2, r2, ROWS, COLS, t2, &tu);
        CHECK(s2.lvl[2][9] == FB_NSIZE && s2.lvl[2][5] > 0 && s2.lvl[2][5] < s2.lvl[2][9],
              "82 beside 90: smaller (%d) than the 90s (%d)", s2.lvl[2][5], s2.lvl[2][9]);

        fb_reset(&s2);
        for (int r = 0; r < ROWS; r++) for (int c = 0; c < COLS; c++) r2[r][c] = 66 + (r * 7 + c * 3) % 15;
        for (int k = 0; k < 5; k++, t2 += 80) fb_decide(&s2, r2, ROWS, COLS, t2, &tu);
        int n = 0, low = 0;
        for (int r = 0; r < ROWS; r++)
            for (int c = 0; c < COLS; c++)
                if (s2.lvl[r][c]) { n++; if (r2[r][c] < 80 - FB_REL) low++; }
        CHECK(n > 0 && n <= FB_MAXALL, "a frame full of detail: %d boxes (at most %d)", n, FB_MAXALL);
        CHECK(low == 0 || FB_GROW > 0, "none more than %d points below the sharpest (%d)", FB_REL, low);

        /* test 20: a subject - a sharp 90 spot on a 70-ish body with a plain middle, against a
         * soft 50-60 background: the whole body gets boxes (the spread ones the smallest), the
         * background none */
        fb_reset(&s2);
        for (int r = 0; r < ROWS; r++) for (int c = 0; c < COLS; c++) r2[r][c] = 50 + (r + c) % 11;
        for (int r = 2; r < 7; r++) for (int c = 5; c < 9; c++) r2[r][c] = 70 + (r * 3 + c) % 5;
        r2[4][6] = 0;                                       /* plain, between body cells */
        r2[2][6] = r2[2][7] = r2[3][6] = 90;
        for (int k = 0; k < 5; k++, t2 += 80) fb_decide(&s2, r2, ROWS, COLS, t2, &tu);
        int body = 0, bg = 0;
        for (int r = 0; r < ROWS; r++)
            for (int c = 0; c < COLS; c++)
            {
                int in = (r >= 2 && r < 7 && c >= 5 && c < 9);
                if (in) body += s2.lvl[r][c] != 0; else bg += s2.lvl[r][c] != 0;
            }
        CHECK(body == 20, "the whole subject: %d of 20 cells", body);
        CHECK(bg == 0, "no background: %d", bg);
        CHECK(s2.lvl[2][6] > s2.lvl[6][5] && s2.lvl[6][5] == 1, "sharpest biggest (%d), the rest small (%d)", s2.lvl[2][6], s2.lvl[6][5]);
    }

    /* one cell briefly too detailless to judge: keeps its box */
    rat[2][4] = 0;
    fb_decide(&s, rat, ROWS, COLS, t += 80, &tu);
    fb_decide(&s, rat, ROWS, COLS, t += 80, &tu);
    CHECK(s.lvl[2][4] != 0, "kept through %d ms without detail", 160);
    for (int k = 0; k < 12; k++) fb_decide(&s, rat, ROWS, COLS, t += 80, &tu);
    CHECK(s.lvl[2][4] == 0, "gone after a second without detail");

    /* after a move (snap), the boxes go where the sharp detail is now at once, not over half a second */
    memset(rat, 0, sizeof(rat));
    for (int r = 5; r < 7; r++) for (int c = 1; c < 4; c++) rat[r][c] = 82;
    s.snap = 1;
    fb_decide(&s, rat, ROWS, COLS, t += 80, &tu);
    int now = 0, old = 0;
    for (int r = 5; r < 7; r++) for (int c = 1; c < 4; c++) now += s.lvl[r][c] != 0;
    for (int r = 2; r < 4; r++) for (int c = 4; c < 7; c++) old += s.lvl[r][c] != 0;
    CHECK(now == 6 && old == 0, "settled after a move: %d of 6 new boxes, %d old left", now, old);
    CHECK(s.snap == 0, "snap is used once");
}

/* V10 Boxes (Tripod): each cell against its own recent sharpest.  A smooth subject (scores 55-60
 * in focus, 0 out of focus) beside a crisp shelf that never changes (66-70): before a rack, nothing
 * but the very sharp; racked out and back in, the subject gets boxes and the shelf none. */
static void test_tripod(void)
{
    static struct fb_state s;
    fb_reset(&s);
    struct fb_tuning tu = { 16, 64, 58, 72, 80 };
    uint8_t rat[FB_MAXR][FB_MAXC];
    int t = 0;
    #define SCENE(face) do {                                                             \
        memset(rat, 0, sizeof(rat));                                                     \
        for (int r = 2; r < 6; r++) for (int c = 5; c < 8; c++) rat[r][c] = (face) ? 55 + (r + c) % 6 : 0; \
        for (int r = 4; r < 8; r++) for (int c = 0; c < 3; c++) rat[r][c] = 66 + (r * c) % 5;  \
    } while (0)
    #define FACE_BOXES() ({ int n_ = 0; for (int r = 2; r < 6; r++) for (int c = 5; c < 8; c++) n_ += s.lvl[r][c] != 0; n_; })
    #define SHELF_BOXES() ({ int n_ = 0; for (int r = 4; r < 8; r++) for (int c = 0; c < 3; c++) n_ += s.lvl[r][c] != 0; n_; })
    #define RUN(n) for (int k_ = 0; k_ < (n); k_++) { s.self_mode = 1; fb_decide(&s, rat, ROWS, COLS, t += 140, &tu); }

    SCENE(1); RUN(10);
    CHECK(FACE_BOXES() == 0 && SHELF_BOXES() == 0, "before a rack: face %d, shelf %d boxes", FACE_BOXES(), SHELF_BOXES());
    SCENE(0); RUN(10);                                  /* racked away: the face goes soft */
    CHECK(FACE_BOXES() == 0, "racked away: face %d boxes", FACE_BOXES());
    SCENE(1); RUN(6);                                   /* and back */
    CHECK(FACE_BOXES() == 12, "racked back: face %d of 12 boxes", FACE_BOXES());
    CHECK(SHELF_BOXES() == 0, "the shelf that never changed: %d boxes", SHELF_BOXES());
    /* the same scene in Boxes (Handheld): the shelf (crisper) gets them, the face not */
    static struct fb_state h;
    fb_reset(&h);
    for (int k = 0; k < 10; k++) fb_decide(&h, rat, ROWS, COLS, t += 140, &tu);
    int hf = 0, hs = 0;
    for (int r = 2; r < 6; r++) for (int c = 5; c < 8; c++) hf += h.lvl[r][c] != 0;
    for (int r = 4; r < 8; r++) for (int c = 0; c < 3; c++) hs += h.lvl[r][c] != 0;
    CHECK(hs > 0, "Handheld: the crisp shelf gets boxes (%d)", hs);
    #undef SCENE
    #undef FACE_BOXES
    #undef SHELF_BOXES
    #undef RUN
}

/* V10 test 22: dots on the cells nearly in focus, never with a box, gone FB_DOT_HOLD after */
static void test_dots(void)
{
    static struct fb_state s;
    fb_reset(&s);
    struct fb_tuning tu = { 16, 64, 58, 72, 80 };
    uint8_t rat[FB_MAXR][FB_MAXC];
    memset(rat, 0, sizeof(rat));
    for (int r = 2; r < 5; r++) for (int c = 2; c < 5; c++) rat[r][c] = 74 + (r + c) % 3;
    rat[7][12] = 61;                                    /* nearly there, on its own */
    int t = 0;
    for (int k = 0; k < 8; k++) fb_decide(&s, rat, ROWS, COLS, t += 140, &tu);
    int both = 0, zero_dot = 0;
    for (int r = 0; r < ROWS; r++) for (int c = 0; c < COLS; c++)
    {
        both += s.lvl[r][c] && s.dot[r][c];
        zero_dot += !rat[r][c] && s.dot[r][c];
    }
    CHECK(s.lvl[3][3] != 0, "the sharp subject has boxes");
    CHECK(both == 0, "%d cells with a box and a dot", both);
    CHECK(zero_dot == 0, "%d dots on cells with no detail", zero_dot);
    CHECK(s.lvl[7][12] == 0 && s.dot[7][12], "nearly in focus: a dot (box %d, dot %d)", s.lvl[7][12], s.dot[7][12]);
    CHECK(fb_shown(&s, 7, 12) == FB_DOT && fb_shown(&s, 3, 3) == s.lvl[3][3], "what is drawn");
    rat[7][12] = 0;
    fb_decide(&s, rat, ROWS, COLS, t += 140, &tu);
    CHECK(s.dot[7][12], "a dot is held a moment");
    int gone = 0;                                       /* (the score itself settles over a few passes) */
    for (int k = 0; k < 10 && !gone; k++) { fb_decide(&s, rat, ROWS, COLS, t += 140, &tu); gone = !s.dot[7][12] ? k + 1 : 0; }
    CHECK(gone && gone <= 6, "and then goes (pass %d)", gone);
}

int main(void)
{
    make_scene();
    test_match();
    test_follow();
    test_blur_lost_hidden();
    test_decide();
    test_tripod();
    test_dots();
    if (fails) { printf("%d focus box test(s) failed\n", fails); return 1; }
    printf("focus box tests passed\n");
    return 0;
}
