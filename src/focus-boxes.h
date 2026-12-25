/** \file
 * Focus Boxes (V10): the decisions, kept apart from the camera so tests/fbox_tests.c and a replay of
 * recorded Live View can run this very code on a computer.  zebra.c measures each cell's sharpness
 * score (fb_cell_measure), samples the brightness profiles below, and draws the boxes.
 *
 * V10 test 16 (recorded on the camera, replayed): handheld, the old "camera moving" mode (made for
 * pans) was on almost all the time; it dropped the smoothing, so every small shift and every bit of
 * shake blur blinked boxes.  And about 57 cells were above the line to keep a box on a steady frame,
 * against 13 truly sharp ones, so the weakest kept trading places under the 30-box limit.  Now:
 * - the picture's shift is measured from brightness profiles and the boxes move with it; while the
 *   picture is smeared they hold their decisions; when it cannot be followed they carry on at the
 *   last speed, then hide until it settles
 * - V10 test 17 (a moderate handheld pan: boxes still had to catch up): the grid floats with the
 *   picture pixel by pixel, for measuring and drawing (test 16 moved a whole cell at 3/4 of one);
 *   every measured shift counts (test 16 ignored up to 4 px: a slow pan went unseen); when the
 *   picture settles after a move, every cell is judged afresh at once (no half second of old boxes
 *   lingering where the subject was: the "catching up")
 * - 1x3: a stricter line (the recording: soft areas up to ~61, sharp detail 70-89)
 * - a box shown keeps its place against a newcomer with almost the same score
 * - a cell that briefly has too little detail to judge keeps its score for a moment
 */
#ifndef _FOCUS_BOXES_H_
#define _FOCUS_BOXES_H_

#include <stdint.h>

#define FB_MAXC 16      /* V10 test 12: 16 across (was 20), like the Varicam's ~15: bigger cells, steadier scores */
#define FB_MAXR 14
#ifndef FB_MAXBOX
#define FB_MAXBOX 12    /* V10 test 19: at most 12 boxes (was 30) */
#endif

/* V10 test 19: like the Varicam - boxes only near the sharpest part of the picture, sized by how
 * sharp.  The reference is the FB_PEAK_RANK-th sharpest cell (a single glint does not count), it
 * rises at once and falls back slowly; a box needs FB_REL points of it (and the family's "on"
 * level), and grows through FB_NSIZE sizes up to the reference. */
#ifndef FB_REL
#define FB_REL      12
#endif
#ifndef FB_PEAK_RANK
#define FB_PEAK_RANK 3
#endif
#ifndef FB_NSIZE
#define FB_NSIZE    5
#endif
#define FB_PEAK_FALL 8
/* V10 test 20: the whole subject.  From the boxes above, boxes spread to touching cells within
 * FB_GROW points of the reference (and above the family's "off" level): the rest of the subject,
 * nearly as sharp, but not the softer background.  A plain cell (no detail to judge) between two
 * such cells, across or up and down, is part of the subject too.  Spread boxes get the smallest
 * size; at most FB_MAXALL boxes in all. */
/* V10 test 21: each cell against itself.  How much detail a surface shows in focus depends on the
 * surface (smooth skin has far less than hair or a shelf edge), so no one level means "in focus".
 * Each cell remembers its own sharpest and softest smoothed score of the last few seconds (moving
 * with the picture): a cell is in focus when it is near its own best (within FB_NEAR) and that best
 * is clearly above its softest (by FB_SWING) - it has been seen to sharpen.  A surface that never
 * changes (out of the focus range, or nothing racked yet) gets no box.  The memory forgets FB_FORGET points a
 * second, and is wiped when the picture is lost.  Boxes (Tripod) only (s->self_mode): handheld, shake
 * makes every cell's score swing like a focus pull. */
#ifndef FB_SWING
#define FB_SWING    15
#endif
#ifndef FB_NEAR
#define FB_NEAR     6
#endif
#ifndef FB_FORGET
#define FB_FORGET   4
#endif
/* V10 test 22: dots, as on Panasonic's focus squares.  A cell nearly in focus - just below where
 * a box starts (FB_DOT_GAP points; in Boxes (Tripod), sharpened a little, not yet a box) - shows a
 * small dot instead of nothing, so a cell crossing the line goes dot <-> box rather than blinking
 * on and off.  A dot stays FB_DOT_HOLD after its cell last qualified; at most FB_MAXDOT. */
#define FB_DOT      9           /* the drawn level of a dot (boxes are 1..FB_NSIZE) */
#ifndef FB_DOT_GAP
#define FB_DOT_GAP  8
#endif
#ifndef FB_DOT_HOLD
#define FB_DOT_HOLD 300
#endif
/* V10 test 23: at most FB_MAXMARK on the screen, boxes and dots together (the boxes first) */
#ifndef FB_MAXMARK
#define FB_MAXMARK  25
#endif
#ifndef FB_MAXDOT
#define FB_MAXDOT   5           /* test 23: 40 -> 5 */
#endif

#ifndef FB_GROW
#define FB_GROW     22
#endif
#ifndef FB_MAXALL
#define FB_MAXALL   20          /* test 23: 40 -> 20 */
#endif      /* the reference falls 1 point (8/8) a pass at most */

#define FB_HYST     3       /* a box changes size, or goes, only 3 points past the step */
#define FB_SURE     70      /* sure enough on its own; below this a cell also needs a neighbour still in focus */
#ifndef FB_KEEP
#define FB_KEEP 8       /* ranking: a box already shown counts 8 points more (was 3: swapped with near-equals) */
#endif
#define FB_ON_MS    100     /* a cell must be in focus this long before its box appears */
#ifndef FB_OFF_MS
#define FB_OFF_MS 500     /* and out of focus this long before it goes (was 300) */
#endif
#ifndef FB_ZERO_MS
#define FB_ZERO_MS 400     /* a cell with too little detail to judge keeps its score this long */
#endif

/* motion */
#define FB_PROF_STEP 4      /* the picture is sampled every 4 px across and down (2 pixels at each point) */
#define FB_PROF_MAX 240     /* profile points */
#define FB_SEARCH   12      /* shifts searched: +-12 points = +-48 px */
#ifndef FB_DEAD
#define FB_DEAD     3       /* the grid moves once the picture has moved this far (px) in total (test 16
                             * ignored each pass's shift up to 4 px, so a slow pan went unseen) */
#endif
#ifndef FB_LEAD_MIN
#define FB_LEAD_MIN 40      /* px/s: slower than this, the boxes are not drawn ahead */
#endif
#define FB_LEAD_MAX_MS 150  /* drawn ahead by at most this much time */
#ifndef FB_Q_MIN
#define FB_Q_MIN 80      /* match quality (0..100) below this: the picture cannot be followed (test 17 tried 65:
                          * smeared handheld frames then gave wrong shifts, boxes went the wrong way) */
#endif
#ifndef FB_BLUR
#define FB_BLUR 12      /* px per 100 ms: faster than this, the picture is smeared: hold */
#endif
#ifndef FB_LOST_MS
#define FB_LOST_MS 100     /* cannot follow for this long: hide until it settles (300 left boxes behind on a pan) */
#endif

struct fb_tuning { uint8_t edge, on, off, mid, big; };

enum { FB_STEADY = 0, FB_BLURRED, FB_LOST, FB_HIDDEN };

struct fb_state
{
    /* decisions */
    int valid;
    uint16_t sm[FB_MAXR][FB_MAXC];      /* smoothed score, 1/8 points */
    uint8_t  lvl[FB_MAXR][FB_MAXC];     /* box size level shown (0 none, 1..3) */
    int      since[FB_MAXR][FB_MAXC];   /* when the cell last switched between in and out of focus */
    int      zero[FB_MAXR][FB_MAXC];    /* since when the cell has had too little detail (-1: it has enough) */
    uint8_t  sc[FB_MAXR][FB_MAXC];      /* smoothed score, points (for the caller) */
    /* motion */
    int prof_ok, ncol, nrow, last_t;
    int colp[FB_PROF_MAX], rowp[FB_PROF_MAX];
    int acc_x, acc_y;                   /* picture shift not passed on to the cells (under half a cell): the grid
                                         * floats by this much, for measuring and drawing (V10 test 17) */
    int res_x, res_y;                   /* measured movement not yet passed to the grid (px) */
    int peak8;                          /* test 19: the reference sharpness, in 1/8 points */
    int16_t best8[FB_MAXR][FB_MAXC];    /* test 21: each cell's own sharpest lately, 1/8 points (-1: not known) */
    int16_t low8[FB_MAXR][FB_MAXC];     /* and its softest */
    int mem_t;                          /* when the memory last moved */
    int self_mode;
    uint8_t dot[FB_MAXR][FB_MAXC];      /* test 22: a dot shown (no box) */
    int dot_t[FB_MAXR][FB_MAXC];        /* when its cell last qualified for one */                      /* set by the caller: 1 Boxes (Tripod) - each cell against itself;
                                         * 0 Boxes (Handheld) - near the frame's sharpest, spread over the subject */
    int snap;                           /* the picture has settled after a move: judge every cell at once */
    int lost_since, lost, hidden;
    int last_dx, last_dy, last_q;       /* for the curious */
    int vx, vy, pvx, pvy;               /* picture speed (px/s): this pass's and the one before */
    int pass_ms;                        /* time between passes */
};

static inline int fb_abs(int v) { return v < 0 ? -v : v; }

static void fb_reset(struct fb_state * s)
{
    s->valid = 0; s->prof_ok = 0; s->acc_x = s->acc_y = 0; s->snap = 0; s->res_x = s->res_y = 0; s->peak8 = 0;
    s->vx = s->vy = s->pvx = s->pvy = 0; s->pass_ms = 0;
    s->lost = 0; s->hidden = 0; s->lost_since = 0;
    for (int r = 0; r < FB_MAXR; r++)
        for (int c = 0; c < FB_MAXC; c++)
        {
            s->sm[r][c] = 0; s->lvl[r][c] = 0; s->since[r][c] = 0; s->zero[r][c] = -1; s->sc[r][c] = 0;
            s->best8[r][c] = s->low8[r][c] = -1;
            s->dot[r][c] = 0; s->dot_t[r][c] = 0;
        }
    s->mem_t = 0;
}

/* Brightness profiles of the grid area (screen coordinates x0, y0, w, h), from one grid of samples
 * every FB_PROF_STEP px across and down, so neither direction is favoured: the column profile (one
 * point per 4 px across, summed down) and the row profile (one per 4 px down, summed across).
 * pair(ctx, x, y) returns the luma of screen pixels x and x+1 at row y, added. */
static void fb_profiles(int (*pair)(void * ctx, int x, int y), void * ctx, int x0, int y0, int w, int h,
                        int * colp, int * ncol, int * rowp, int * nrow)
{
    int nc = w / FB_PROF_STEP, nr = h / FB_PROF_STEP;
    if (nc > FB_PROF_MAX) nc = FB_PROF_MAX;
    if (nr > FB_PROF_MAX) nr = FB_PROF_MAX;
    for (int i = 0; i < nc; i++) colp[i] = 0;
    for (int j = 0; j < nr; j++)
    {
        int v = 0;
        for (int i = 0; i < nc; i++)
        {
            int p = pair(ctx, x0 + FB_PROF_STEP * i, y0 + FB_PROF_STEP * j);
            colp[i] += p; v += p;
        }
        rowp[j] = v;
    }
    *ncol = nc; *nrow = nr;
}

/* b[i] ~ a[i - s]: the best shift, in pixels, and how well it matches (0..100).  Each shift is
 * compared on the overlap only, with the overlap's own average brightness taken out of both (new
 * picture coming in at the edge changes the whole profile's average, not the match).  The pixels
 * between profile points come from the errors either side of the best one (a slow drift of 1-3 px a
 * pass would otherwise read as no movement at all, and the boxes would fall behind). */
static void fb_match(const int * a, const int * b, int n, int * best_px, int * q100)
{
    int64_t best = -1; int bs = 0;
    int64_t err[2 * FB_SEARCH + 1];
    for (int s = -FB_SEARCH; s <= FB_SEARCH; s++)
    {
        err[s + FB_SEARCH] = -1;
        int lo = s > 0 ? s : 0, hi = s < 0 ? n + s : n;
        int m = hi - lo;
        if (m < n / 2) continue;
        int64_t sa = 0, sb = 0;
        for (int i = lo; i < hi; i++) { sa += a[i - s]; sb += b[i]; }
        int ma = (int)(sa / m), mb = (int)(sb / m);
        int64_t e = 0;
        for (int i = lo; i < hi; i++) e += fb_abs((b[i] - mb) - (a[i - s] - ma));
        e = e * 1000 / m;
        err[s + FB_SEARCH] = e;
        if (best < 0 || e < best) { best = e; bs = s; }
    }
    int64_t sa = 0;
    for (int i = 0; i < n; i++) sa += a[i];
    int ma = (int)(sa / n);
    int64_t flat = 0;
    for (int i = 0; i < n; i++) flat += fb_abs(a[i] - ma);
    flat = flat * 1000 / n;
    int px = FB_PROF_STEP * bs;
    int64_t el = bs > -FB_SEARCH ? err[bs - 1 + FB_SEARCH] : -1;
    int64_t er = bs <  FB_SEARCH ? err[bs + 1 + FB_SEARCH] : -1;
    if (best >= 0 && el >= 0 && er >= 0)
    {
        /* the error grows about linearly either side of the true shift: where the two lines meet */
        int64_t rise = (el > er ? el : er) - best;
        int64_t num = (el - er) * FB_PROF_STEP, den = 2 * rise;
        if (rise > 0) px += (int)((num + (num >= 0 ? den / 2 : -den / 2)) / den);
    }
    *best_px = px;
    *q100 = (flat > 0 && best >= 0) ? (int)(100 - best * 100 / flat) : 0;
}

/* moves every cell's state by (cx, cy) cells; the cells left behind start empty */
static void fb_shift_cells(struct fb_state * s, int cx, int cy, int rows, int cols)
{
    #define FB_SHIFT(arr, empty) do {                                                       \
        for (int r = (cy > 0 ? rows - 1 : 0); cy > 0 ? r >= 0 : r < rows; r += (cy > 0 ? -1 : 1)) \
            for (int c = (cx > 0 ? cols - 1 : 0); cx > 0 ? c >= 0 : c < cols; c += (cx > 0 ? -1 : 1)) \
            {                                                                               \
                int sr = r - cy, scc = c - cx;                                              \
                s->arr[r][c] = (sr >= 0 && sr < rows && scc >= 0 && scc < cols) ? s->arr[sr][scc] : (empty); \
            }                                                                               \
    } while (0)
    FB_SHIFT(sm, 0); FB_SHIFT(lvl, 0); FB_SHIFT(since, 0); FB_SHIFT(zero, 0);
    FB_SHIFT(best8, -1); FB_SHIFT(low8, -1);
    FB_SHIFT(dot, 0); FB_SHIFT(dot_t, 0);
    #undef FB_SHIFT
}

/* the picture moved (dx, dy): the grid floats with it; whole cells of it go to the cells' state, so
 * the float stays within half a cell (and the boxes glide with the picture, no jumps) */
static void fb_follow(struct fb_state * s, int dx, int dy, int cell, int rows, int cols)
{
    s->acc_x += dx; s->acc_y += dy;
    int cx = 0, cy = 0;
    if (2 * fb_abs(s->acc_x) > cell)
    {
        int n = (2 * fb_abs(s->acc_x) + cell) / (2 * cell);
        cx = s->acc_x > 0 ? n : -n;
    }
    if (2 * fb_abs(s->acc_y) > cell)
    {
        int n = (2 * fb_abs(s->acc_y) + cell) / (2 * cell);
        cy = s->acc_y > 0 ? n : -n;
    }
    if (cx || cy)
    {
        fb_shift_cells(s, cx, cy, rows, cols);
        s->acc_x -= cx * cell; s->acc_y -= cy * cell;
    }
}

/* The picture's movement since the last pass, from this pass's profiles: shifts the cells' state
 * with it and says what to do now (FB_STEADY: judge the cells; FB_BLURRED, FB_LOST: keep the boxes
 * as they are; FB_HIDDEN: no boxes). */
static int fb_motion(struct fb_state * s, const int * colp, int ncol, const int * rowp, int nrow,
                     int t0, int cell, int rows, int cols)
{
    int mode = FB_STEADY;
    if (s->prof_ok && ncol == s->ncol && nrow == s->nrow)
    {
        int dx, qx, dy, qy;
        fb_match(s->colp, colp, ncol, &dx, &qx);
        fb_match(s->rowp, rowp, nrow, &dy, &qy);
        int q = qx < qy ? qx : qy;
        s->last_dx = dx; s->last_dy = dy; s->last_q = q;
        int big = fb_abs(dx) > fb_abs(dy) ? fb_abs(dx) : fb_abs(dy);
        int dt = t0 - s->last_t; if (dt < 1) dt = 1;
        s->pass_ms = dt;
        s->pvx = s->vx; s->pvy = s->vy; s->vx = s->vy = 0;
        if (q < FB_Q_MIN || big >= FB_PROF_STEP * FB_SEARCH - FB_PROF_STEP)
        {
            mode = FB_LOST;
        }
        else
        {
            s->lost = 0;
            s->vx = dx * 1000 / dt; s->vy = dy * 1000 / dt;
            /* movement is gathered until it adds up to FB_DEAD px: a slow drift is followed, a
             * 1-2 px tremble does not keep nudging the grid (each nudge changes the cells' scores) */
            s->res_x += dx; s->res_y += dy;
            int fx = fb_abs(s->res_x) >= FB_DEAD ? s->res_x : 0, fy = fb_abs(s->res_y) >= FB_DEAD ? s->res_y : 0;
            if (fx || fy) { fb_follow(s, fx, fy, cell, rows, cols); s->res_x -= fx; s->res_y -= fy; }
            mode = (big * 100 > FB_BLUR * dt) ? FB_BLURRED : FB_STEADY;
        }
    }
    for (int k = 0; k < ncol; k++) s->colp[k] = colp[k];
    for (int k = 0; k < nrow; k++) s->rowp[k] = rowp[k];
    s->ncol = ncol; s->nrow = nrow; s->prof_ok = 1; s->last_t = t0;

    if (mode == FB_LOST)
    {
        if (!s->lost) { s->lost = 1; s->lost_since = t0; }
        if (t0 - s->lost_since >= FB_LOST_MS) s->hidden = 1;
        if (s->hidden)
        {
            for (int r = 0; r < rows; r++)
                for (int c = 0; c < cols; c++)
                    s->lvl[r][c] = 0, s->best8[r][c] = s->low8[r][c] = -1,   /* test 21: new content */
                    s->dot[r][c] = 0, s->dot_t[r][c] = 0;
            s->valid = 0; s->acc_x = s->acc_y = 0; s->res_x = s->res_y = 0;
            return FB_HIDDEN;
        }
        s->snap = 1;
        return FB_LOST;
    }
    if (s->hidden && mode == FB_STEADY) s->hidden = 0;
    if (s->hidden) return FB_HIDDEN;
    if (mode == FB_BLURRED) s->snap = 1;    /* when it settles, the cells are judged afresh at once */
    return mode;
}

/* V10 test 18: the boxes are drawn a little ahead, where the picture will be when they show.
 * The picture on the screen is newer than the frame the pass measured (measuring takes time, and
 * the boxes then stay up until the next pass), so on a slow pan they trailed the subject.  Only
 * for a steady move: two passes in a row the same way, each faster than FB_LEAD_MIN px/s (a
 * tremble goes back and forth, and gets no lead). */
static int fb_lead1(int v, int pv, int ms, int lim)
{
    if (fb_abs(v) < FB_LEAD_MIN || fb_abs(pv) < FB_LEAD_MIN || (v > 0) != (pv > 0)) return 0;
    int l = (v + pv) / 2 * ms / 1000;
    return l > lim ? lim : l < -lim ? -lim : l;
}

static void fb_lead(const struct fb_state * s, int ms, int lim, int * lx, int * ly)
{
    if (ms > FB_LEAD_MAX_MS) ms = FB_LEAD_MAX_MS;
    *lx = fb_lead1(s->vx, s->pvx, ms, lim);
    *ly = fb_lead1(s->vy, s->pvy, ms, lim);
}

/* A steady pass: the cells' raw scores (0 = too little detail to judge) -> the boxes, in s->lvl */
static void fb_decide(struct fb_state * s, const uint8_t rat[FB_MAXR][FB_MAXC], int rows, int cols, int t0,
                      const struct fb_tuning * tu)
{
    /* Steadier scores.  Each cell's score is averaged over the last few passes; a change of 10 points
     * or more is taken at once only when at least two neighbours changed the same way (turning the
     * focus ring moves an area; noise is one cell at a time).  sm[] keeps 1/8 points. */
    static int8_t jmp[FB_MAXR][FB_MAXC];
    static uint8_t agreed[FB_MAXR][FB_MAXC];
    for (int r = 0; r < rows; r++)
        for (int c = 0; c < cols; c++)
        {
            int d8 = rat[r][c] * 8 - (int) s->sm[r][c];
            jmp[r][c] = (rat[r][c] && d8 >= 80) ? 1 : (d8 <= -80) ? -1 : 0;
        }
    for (int r = 0; r < rows; r++)
    {
        for (int c = 0; c < cols; c++)
        {
            if (rat[r][c] == 0 && s->valid && !s->snap)     /* after a move the old content is gone */
            {
                if (s->zero[r][c] < 0) s->zero[r][c] = t0;
                if (t0 - s->zero[r][c] < FB_ZERO_MS)
                {
                    agreed[r][c] = 0;
                    s->sc[r][c] = (s->sm[r][c] + 4) / 8;
                    continue;                           /* keep it a moment */
                }
            }
            else
            {
                s->zero[r][c] = -1;
            }
            int v8 = rat[r][c] * 8;
            int d8 = v8 - (int) s->sm[r][c];
            int same = 0;
            if (jmp[r][c])
                for (int rr = (r > 0 ? r - 1 : 0); rr <= (r < rows - 1 ? r + 1 : rows - 1); rr++)
                    for (int cc = (c > 0 ? c - 1 : 0); cc <= (c < cols - 1 ? c + 1 : cols - 1); cc++)
                        if ((rr != r || cc != c) && jmp[rr][cc] == jmp[r][c]) same++;
            agreed[r][c] = (jmp[r][c] && same >= 2);
            if (!s->valid || agreed[r][c] || s->snap)
                s->sm[r][c] = v8;
            else
                s->sm[r][c] = (int) s->sm[r][c] + d8 / 4;
            s->sc[r][c] = (s->sm[r][c] + 4) / 8;
        }
    }

    /* test 19: the reference - the FB_PEAK_RANK-th sharpest cell, at once up, slowly down */
    int top[FB_PEAK_RANK];
    for (int k = 0; k < FB_PEAK_RANK; k++) top[k] = 0;
    for (int r = 0; r < rows; r++)
        for (int c = 0; c < cols; c++)
        {
            int v = s->sm[r][c];
            for (int k = 0; k < FB_PEAK_RANK; k++)
                if (v > top[k]) { int t = top[k]; top[k] = v; v = t; }
        }
    int p8 = top[FB_PEAK_RANK - 1];
    if (!s->valid || s->snap || p8 >= s->peak8) s->peak8 = p8;
    else s->peak8 -= (s->peak8 - p8 < FB_PEAK_FALL) ? s->peak8 - p8 : FB_PEAK_FALL;
    int peak = (s->peak8 + 4) / 8;

    /* test 21: each cell's own sharpest and softest lately */
    int self_ok[FB_MAXR][FB_MAXC];
    {
        int dt = s->mem_t ? t0 - s->mem_t : 0;
        if (dt < 0 || dt > 2000) dt = 0;
        s->mem_t = t0;
        int fall8 = dt * FB_FORGET * 8 / 1000;
        for (int r = 0; r < rows; r++)
            for (int c = 0; c < cols; c++)
            {
                int v8 = s->sc[r][c] * 8;
                int b = s->best8[r][c], l = s->low8[r][c];
                if (b < 0) { b = l = v8; }
                b = (v8 >= b) ? v8 : (b - fall8 > v8 ? b - fall8 : v8);
                l = (v8 <= l) ? v8 : (l + fall8 < v8 ? l + fall8 : v8);
                s->best8[r][c] = b; s->low8[r][c] = l;
                int v = s->sc[r][c], bp = (b + 4) / 8, lp = (l + 4) / 8;
                int was = s->lvl[r][c] != 0;
                self_ok[r][c] = s->self_mode && v > 0 && v >= tu->off - 10 &&
                                bp - lp >= FB_SWING - (was ? FB_HYST : 0) &&
                                bp - v <= FB_NEAR + (was ? FB_HYST : 0);
            }
    }

    /* a box from here (and the family's own "on" level); it goes FB_HYST below */
    int thr = peak - FB_REL;
    if (thr < tu->on) thr = tu->on;
    int span = peak - thr; if (span < 1) span = 1;

    if (!s->valid)
        for (int r = 0; r < FB_MAXR; r++)
            for (int c = 0; c < FB_MAXC; c++) { s->lvl[r][c] = 0; s->since[r][c] = 0; }
    static uint8_t lvl[FB_MAXR][FB_MAXC];
    for (int r = 0; r < rows; r++)
    {
        for (int c = 0; c < cols; c++)
        {
            int v = s->sc[r][c], old = s->lvl[r][c], L = 0;
            if (v >= thr || (old && v >= thr - FB_HYST))
            {
                /* the size: 1 at the threshold, FB_NSIZE at the reference */
                int d = v - thr; if (d < 0) d = 0;
                L = 1 + (d * (FB_NSIZE - 1) + span / 2) / span;
                if (L > FB_NSIZE) L = FB_NSIZE;
                /* a size changes only once 2 points past the step between them */
                if (old && L != old && L - old <= 1 && old - L <= 1)
                {
                    int edge = thr + (2 * (L > old ? L : old) - 3) * span / (2 * (FB_NSIZE - 1));
                    if (L > old ? v < edge + 2 : v > edge - 2) L = old;
                }
            }
            /* Boxes (Tripod): only by each cell's own memory (the frame's sharpest is often a crisp
             * shelf or hair that never changes with focus) */
            if (s->self_mode) L = 0;
            if (self_ok[r][c] && !L)
            {
                /* size: how much it gained by focusing */
                int sw = (s->best8[r][c] - s->low8[r][c] + 4) / 8;
                L = 1 + (sw - FB_SWING) * (FB_NSIZE - 1) / 30;
                if (L < 1) L = 1;
                if (L > FB_NSIZE) L = FB_NSIZE;
            }
            if (L && v < FB_SURE && !self_ok[r][c])
            {
                /* a neighbour must agree (one sharp cell alone is often noise or a glint) */
                int ok = 0;
                for (int rr = (r > 0 ? r - 1 : 0); rr <= (r < rows - 1 ? r + 1 : rows - 1) && !ok; rr++)
                    for (int cc = (c > 0 ? c - 1 : 0); cc <= (c < cols - 1 ? c + 1 : cols - 1); cc++)
                        if ((rr != r || cc != c) && s->sc[rr][cc] >= thr - FB_HYST) { ok = 1; break; }
                if (!ok) L = 0;
            }
            lvl[r][c] = L;
        }
    }

    /* test 20: spread over the subject */
    if (FB_GROW > 0)
    {
        int gthr = peak - FB_GROW;
        if (gthr < tu->off) gthr = tu->off;
        static uint8_t subj[FB_MAXR][FB_MAXC];
        static uint8_t qr[FB_MAXR * FB_MAXC], qc[FB_MAXR * FB_MAXC];
        int qn = 0;
        for (int r = 0; r < rows; r++)
            for (int c = 0; c < cols; c++)
            {
                subj[r][c] = lvl[r][c] != 0;
                if (subj[r][c]) { qr[qn] = r; qc[qn] = c; qn++; }
            }
        for (int k = 0; k < qn; k++)
        {
            int r0 = qr[k], c0 = qc[k];
            for (int rr = (r0 > 0 ? r0 - 1 : 0); rr <= (r0 < rows - 1 ? r0 + 1 : rows - 1); rr++)
                for (int cc = (c0 > 0 ? c0 - 1 : 0); cc <= (c0 < cols - 1 ? c0 + 1 : cols - 1); cc++)
                {
                    if (subj[rr][cc]) continue;
                    int v = s->sc[rr][cc];
                    int grow;
                    if (s->self_mode)
                    {
                        /* test 21: a neighbour that has also sharpened, a little less */
                        int bp = (s->best8[rr][cc] + 4) / 8, lp = (s->low8[rr][cc] + 4) / 8;
                        grow = v > 0 && bp - lp >= FB_SWING / 2 && bp - v <= 2 * FB_NEAR;
                    }
                    else
                        grow = v >= gthr || (s->lvl[rr][cc] && v >= gthr - FB_HYST);
                    if (grow)
                    {
                        subj[rr][cc] = 2; lvl[rr][cc] = 1;
                        qr[qn] = rr; qc[qn] = cc; qn++;
                    }
                }
        }
        /* plain cells inside the subject */
        for (int r = 0; r < rows; r++)
            for (int c = 0; c < cols; c++)
            {
                if (subj[r][c] || s->sc[r][c] >= tu->off) continue;     /* soft detail is background */
                int across = (c > 0 && c < cols - 1 && subj[r][c - 1] && subj[r][c + 1] && subj[r][c - 1] != 3 && subj[r][c + 1] != 3);
                int updown = (r > 0 && r < rows - 1 && subj[r - 1][c] && subj[r + 1][c] && subj[r - 1][c] != 3 && subj[r + 1][c] != 3);
                if (across || updown) { subj[r][c] = 3; lvl[r][c] = 1; }
            }
    }

    /* timing: appear after FB_ON_MS in focus, go after FB_OFF_MS out (a size change at once);
     * a change agreed by the neighbours (focus ring) is taken at once */
    for (int r = 0; r < rows; r++)
        for (int c = 0; c < cols; c++)
        {
            int shown = s->lvl[r][c] != 0, in = lvl[r][c] != 0;
            if (in == shown) { s->since[r][c] = t0; continue; }
            if (!s->valid || agreed[r][c] || s->snap) continue;
            if (t0 - s->since[r][c] < (in ? FB_ON_MS : FB_OFF_MS))
                lvl[r][c] = shown ? s->lvl[r][c] : 0;
        }

    /* at most FB_MAXBOX, the sharpest first; a box already shown counts FB_KEEP more */
    static uint8_t want[FB_MAXR][FB_MAXC];
    for (int r = 0; r < FB_MAXR; r++) for (int c = 0; c < FB_MAXC; c++) want[r][c] = 0;
    int nbox = 0;
    for (int k = 0; k < (FB_GROW > 0 ? FB_MAXALL : FB_MAXBOX) && k < FB_MAXMARK; k++)
    {
        int pr = -1, pc = -1, pv = 0;
        for (int r = 0; r < rows; r++)
            for (int c = 0; c < cols; c++)
            {
                if (want[r][c] || !lvl[r][c]) continue;
                int rank = s->sc[r][c] + (s->lvl[r][c] ? FB_KEEP : 0) + 1;
                if (rank > pv) { pv = rank; pr = r; pc = c; }
            }
        if (pr < 0) break;
        want[pr][pc] = 1;
        nbox++;
    }
    for (int r = 0; r < rows; r++)
        for (int c = 0; c < cols; c++)
            s->lvl[r][c] = want[r][c] ? lvl[r][c] : 0;

    /* test 22: dots on the cells nearly in focus */
    {
        static uint8_t cand[FB_MAXR][FB_MAXC], had[FB_MAXR][FB_MAXC];
        for (int r = 0; r < rows; r++)
            for (int c = 0; c < cols; c++)
            {
                int v = s->sc[r][c], was = s->dot[r][c], q;
                if (s->self_mode)
                {
                    int bp = (s->best8[r][c] + 4) / 8, lp = (s->low8[r][c] + 4) / 8;
                    q = v > 0 && s->best8[r][c] >= 0 && bp - lp >= FB_SWING / 2 - (was ? FB_HYST : 0) &&
                        bp - v <= 2 * FB_NEAR + (was ? FB_HYST : 0);
                }
                else
                    q = v > 0 && v >= thr - FB_DOT_GAP - (was ? FB_HYST : 0);
                if (q) s->dot_t[r][c] = t0 ? t0 : 1;
                cand[r][c] = !s->lvl[r][c] && s->dot_t[r][c] && t0 - s->dot_t[r][c] < FB_DOT_HOLD;
                had[r][c] = was;
                s->dot[r][c] = 0;
            }
        for (int k = 0; k < FB_MAXDOT && k < FB_MAXMARK - nbox; k++)
        {
            int pr = -1, pc = -1, pv = -1;
            for (int r = 0; r < rows; r++)
                for (int c = 0; c < cols; c++)
                {
                    /* a dot already shown counts FB_KEEP more (no swapping at the limit) */
                    int rank = s->sc[r][c] + (had[r][c] ? FB_KEEP : 0);
                    if (cand[r][c] && !s->dot[r][c] && rank > pv) { pv = rank; pr = r; pc = c; }
                }
            if (pr < 0) break;
            s->dot[pr][pc] = 1;
        }
    }
    s->valid = 1;
    s->snap = 0;
}

/* what to draw in a cell: a box (1..FB_NSIZE), a dot (FB_DOT) or nothing */
static inline int fb_shown(const struct fb_state * s, int r, int c)
{
    return s->lvl[r][c] ? s->lvl[r][c] : s->dot[r][c] ? FB_DOT : 0;
}

#endif
