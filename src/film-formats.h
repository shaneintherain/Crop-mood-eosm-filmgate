/** \file
 * Film Formats for the EOS M: the one table that crop_rec and mlv_lite both read.
 *
 * Recording windows that match real film gates at 1:1 pixel scale on the EOS M sensor
 * (22.3 mm / 5184 px = ~4.30 um per pixel).
 *   "Actual" = the true physical gate size at 1:1.
 *   "Crop"   = a smaller window, because the true gate would need more pixels than the
 *              camera can read out in a stable video mode.
 * The window is centered inside the current crop_rec readout (see the 'mode' column).
 *
 * Widths are multiples of 16 (8 for the full-width CROP MOOD frames, 1736) and heights
 * are even, so mlv_lite (width rounded down to 8) and film_align_res_y() in
 * mlv_lite leaves them unchanged and the "Recorded Size" shown in the Movie menu is
 * exactly what is written.  tests/film_tests.c checks this (and the rest of this table)
 * on a computer.
 *
 * To change a size or a name: edit it here, once.  Nothing else needs to match.
 *
 * Header-only (static const data), so each module gets its own private copy.
 */
#ifndef _FILM_FORMATS_H_
#define _FILM_FORMATS_H_

#define FILM_FRAME_COUNT   33   /* entries in film_frames[], including OFF at index 0 */
#define FILM_FORMAT_COUNT  13   /* Film Formats in the Movie menu (all three standards) */
#define FILM_FILM_COUNT    6    /* the first six are the FILM standard */
#define FILM_VIDEO_COUNT   5    /* the next five are the VIDEO standard */
#define FILM_CM_FIRST      (FILM_FILM_COUNT + FILM_VIDEO_COUNT)   /* the rest are CROP MOOD */

/* Sensor readouts the formats are cut from (the crop_rec 1:1 / 3x3 modes).  kn/kd is the
 * scale of one readout pixel on the camera's 720x480 LCD layer (used for the black-bar frame). */
enum { FILM_RO_3X3, FILM_RO_3K, FILM_RO_1440, FILM_RO_1280, FILM_RO_25K, FILM_RO_1X3, FILM_RO_1620, FILM_RO_28K, FILM_RO_NARROW, FILM_RO_1X3N, FILM_RO_SMALL, FILM_RO_SMALL43, FILM_RO_SMALL14, FILM_RO_MEDIUM, FILM_RO_LARGE, FILM_RO_1X3S, FILM_RO_WIDE, FILM_RO_TALL, FILM_RO_COUNT };

struct film_readout
{
    int w;                  /* readout width  (pixels) */
    int h;                  /* readout height (pixels) */
    int kn;                 /* LCD scale numerator   (rows -> LCD lines) */
    int kd;                 /* LCD scale denominator */
    int bin_x;              /* columns per recorded pixel: 1 (1:1, 3x3) or 3 (1x3: desqueeze 3x in post) */
    int fit_w;              /* width of the readout's preview on the 720 px LCD layer */
    int dx, dy;             /* recorded window moved from the readout centre (raw pixels, + = right / down),
                             * so the frame sits on the sensor centre; the frame line moves with it */
    int other_fit_w;        /* on the other outputs (HDMI), when the preview there is not the one above:  */
    int other_kn, other_kd; /* width and scale of that preview; 0 = the same as above (crop_rec_narrow_fit) */
    int lcd_kn, lcd_kd;     /* on the LCD only, when its preview is zoomed in (V10 8mm): scale, */
    int lcd_fit_w;          /* width of the whole readout on the 720 px layer */
    int lcd_cy;             /* and the LCD line the readout centre sits on (240 when centred); 0 = as above */
    int hdmi_cy;            /* HDMI 1080i full: the line the readout centre sits on; 0 = 240 */
};

/* V10 Wide (16mm 2.35:1): the readout is 2480 columns from 1440p's first one, so the sensor centre (and
 * the frame, dx 40) is 40 columns (12 px of the 720) right of the picture's centre.  crop_rec moves the
 * LCD and HDMI 1080i pictures this many px left (GetShiftValue) and mlv_lite draws the frame there, so
 * the frame is centred on the screen.  Measured: the frame's right edge 2 px from the screen's. */
#define FILM_WIDE_PREVIEW_LEFT_PX 12

/* V10 screen centring (Kill Global Draw Wide tour, Dec 2026): with the recorded windows moved to the
 * sensor centre (film_readouts dx / dy), the frame sat off the centre of the screen in some readouts:
 * LCD (photos inside Canon's recording border) 1x3 6 px low, 7.5 right; 1440p 15 low; Wide 23 low;
 * Large 17 low; 1620p 11 low, 12 left.  HDMI 1080i (Atomos, 1920 x 1080) 1x3 12 low, 1440p 32, Wide 51,
 * Large 34 low.  So crop_rec moves the picture (GetShiftValue) by these, and mlv_lite moves the frame
 * line with it (crop_rec_screen_nudge).  LCD: screen px (x a multiple of 4: the shift is in 8-byte
 * steps).  HDMI 1080i: x in its 1920 px (a multiple of 4), y in buffer lines (2 rows of 1080).  A move
 * that would take the shift below 0 goes only as far as 0.  Not moved: 3x3 (within 2 px), 2.8K (its preview did
 * not take changes), the Close readouts (within ~3 px, Close tour).  HDMI x is worked out from the
 * earlier build's photos and the dx changes since.  Build 48374875361 photos: every mode within 4 px
 * on both, except 1" Actual (LCD 7 low, HDMI 18 rows low) and 2/3" 4:3 on HDMI (15 left, ~24 rows low,
 * its top hidden by the Atomos bar): those two re-tuned.  Build 48381265099: 2/3" 4:3 HDMI now centred
 * across; but both are already as high as the shift goes (HDMI 1620p 0 lines, 1x3 Narrow 2; LCD 1x3
 * Narrow nearly), so 1" stays 13 rows low on HDMI and ~5 px on the LCD, 2/3" 4:3 24 rows low on HDMI. */
struct film_screen_nudge
{
    short lcd_x, lcd_y;     /* + right / down, LCD px */
    short hdmi_x, hdmi_y;   /* + right / down, HDMI px / buffer lines */
};

static const struct film_screen_nudge film_screen_nudges[FILM_RO_COUNT] __attribute__((unused)) =
{
    [FILM_RO_1X3S]  = { -8,  -6, -8,  -6 },    /* S16, 16mm Actual, 1" 16:9 */
    [FILM_RO_1X3N]  = { -4,   5,  0,  -4 },    /* 1" Actual: V10 2090-row readout (the frame 54 rows higher in it,
                                                * the picture centred): measured before, 7 px (LCD) / 18 lines (HDMI)
                                                * low at 0 with the frame 32 rows under the readout centre; worked out */
    [FILM_RO_1440]  = {  0, -15,  8, -16 },    /* 16mm 16:9, 1.85 */
    [FILM_RO_WIDE]  = {  0, -23, 12, -26 },    /* 16mm 2.35 */
    [FILM_RO_LARGE] = {  0, -17, 16, -17 },    /* 2/3" 16:9 */
    [FILM_RO_1620]  = { 12, -11, 44,   2 },    /* 2/3" 4:3 (HDMI y: V10, the picture 8 % smaller, the frame ~22
                                                * of its lines higher; it was ~17-24 low with no room to go up) */
    [FILM_RO_TALL]  = {  4,   0, 12,   0 },    /* S16 2.35:1: first Tall build 4 px (LCD) / 13 px (HDMI) left, centred down */
};

/* V10 centring, second pass (Kill Global Draw Wide tour, both runs within 1 px): mlv_lite starts the
 * recorded window on a multiple of 8 columns ((skip_x + 7) & ~7), which moves it up to 7 columns right:
 * 7 sensor px on 1:1, 21 on 1x3 and 3x3.  With that taken out, the dx below put 1440p (16mm 16:9 /
 * 1.85), Wide (16mm 2.35), 1x3 Narrow (1"), Large (2/3" 16:9) and 1620p (2/3" 4:3) within 2 sensor px
 * of the sensor centre (were 9-22 right).  Left as they are: 3x3 (A35 12 right: its 1696 / 1376 / 1536
 * columns start 4 columns past a multiple of 8, so 12 left or 12 right is the nearest), 1x3 Short (S16 and
 * 16mm Actual 11 right, 1" 16:9 2 left: one dx, three widths), 2.8K (S16 2.35:1, no room).  mlv_lite draws
 * the frame line where the rounded window is.  HDMI sideways (film_frame_fixes hdmi_dx) re-measured
 * against the LCD on the same build: 1x3 Narrow -29 -> -18, Wide -9 -> -4, Large -22 -> -12. */
/* V10 centring (master chart, Dec 2026): recorded windows against Crop Mood 3x3 3:2 (the whole sensor, so
 * its centre is the sensor's): dx / dy below moved so the frames sit on it.  Measured before: 1x3 Short
 * (S16, 16mm Actual, 1" 16:9) 23 left, 31 up; 1x3 Narrow (1") 35 left, 32 up; 1440p (16mm 16:9, 1.85)
 * and Wide (16mm 2.35) 4 left, 38 up; Large (2/3" 16:9) 47 up.  Every frame stays inside its readout
 * (film_tests), so 16mm 16:9 moves 28 of its 38 rows and 16mm Actual / 1" 16:9 sit at the readout's
 * bottom.  Not moved (no spare rows or columns): 3x3 (A35 12 px right: the Crop Mood frames fill the
 * width), 2.8K (S16 2.35:1, 12 right, 58 up), 1620p (2/3" 4:3), 1x3 2.35:1 (Crop Mood 1x3, 32 up); the
 * Close readouts (S8 to 1/4") were within ~11 px.  Even values only (the Bayer pattern). */

/* V10 master chart (Wide tour, Dec 2026): the frame lines against the recorded clips, measured by
 * matching each LCD photo, Atomos frame and clip to the chart.  The top and side edges matched within
 * ~10 sensor px, but the bottom frame line sat above the recording's bottom edge on both outputs
 * (3x3 ~1-1.4 % of the frame height, 2.35:1 on 2.8K / Wide ~4 %), and on HDMI 1080i full the 1x3, 1",
 * 2.8K, 1440p, Wide and Large frame lines sat 9-29 sensor px right of the recording.  Corrections that
 * move the frame line onto the recording: top / bottom edge in 1/1000 of the frame's height
 * (+ = down), and HDMI 1080i full sideways in sensor px (+ = right).  0 = not measured or within the
 * error.  1620p (2/3" 4:3) and the Close chart readouts (S8, 8mm, 1/2", 1/3", 1/4") are not measured. */
struct film_frame_fix
{
    short lcd_t, lcd_b;     /* LCD: top / bottom edge, per mille of the frame height */
    short hdmi_t, hdmi_b;   /* HDMI 1080i full: the same */
    short hdmi_dx;          /* HDMI 1080i full: sideways, sensor px */
};

static const struct film_frame_fix film_frame_fixes[FILM_RO_COUNT] __attribute__((unused)) =
{
    [FILM_RO_3X3]  = {  0, 10,  2, 14,   0 },   /* A35 16:9 -38 / LCD -27, CM 16:9 -45 / -33 rows at the bottom */
    [FILM_RO_1X3S] = {  1,  5,  3,  8, -20 },   /* S16, 16mm Actual: HDMI 15-21 px right */
    [FILM_RO_1X3N] = {  0,  0,  1,  8, -18 },   /* 1" Actual: HDMI 28-30 px right */
    [FILM_RO_28K]  = {  3, 47, -4, 42, -15 },   /* S16 2.35:1: bottom 50 (HDMI) / 56 (LCD) rows short */
    [FILM_RO_1440] = {  5,  8,  3,  5,  -9 },
    [FILM_RO_WIDE] = { 10, 40, 13, 44,  -4 },   /* 16mm 2.35:1: bottom 45 / 40 rows short */
    [FILM_RO_LARGE]= {  0, -6,  4, 11, -12 },   /* 2/3" 16:9: HDMI 21-24 px right */
    [FILM_RO_TALL] = {-17,-17,-17,-17,   0 },   /* S16 2.35:1 at 1270 rows: the preview is placed from the readout's
                                                 * first row as at 1308, so the frame stays where it was on the screen;
                                                 * this takes back the 20 rows (dy) the line would move down (worked out) */
    [FILM_RO_1X3]  = {  3, 10,  6,  8,   0 },   /* Crop Mood 1x3 */
    /* Close chart tour (Dec 2026): on HDMI 1080i the frame lines sat 10-14 sensor px right of the recording,
     * the LCD within ~6 px; 2/3" 4:3 (master chart v2) 19 px right on HDMI */
    [FILM_RO_NARROW]  = { 0, 0, 0, 0, -11 },     /* 1/2" 4:3 */
    [FILM_RO_MEDIUM]  = { 0, 0, 0, 0, -11 },     /* S8, 1/2" 16:9 */
    [FILM_RO_SMALL]   = { 0, 0, 0, 0, -10 },     /* 8mm */
    [FILM_RO_SMALL43] = { 0, 0, 0, 0, -14 },     /* 1/3" */
    [FILM_RO_SMALL14] = { 0, 0, 0, 0, -10 },     /* 1/4" */
    [FILM_RO_1620]    = { 0, 0, 0, 0, -19 },     /* 2/3" 4:3: 19 px right (-38 was double: photo, frame ~half that left) */
};

/* V10: Medium (S8, 1/2" 16:9) reads 168 more rows below the 1072 the preview shows.  At 1072 rows
 * Canon's preview ran at half rate (12 a second at 23.976) until AE was restarted.  It depends on the
 * size of the readout (V10 rate tests 2 and 3, at 23.976): Medium (1600 wide) 1120 and 1160 rows froze,
 * 1200 to 1280 full rate.  The extra rows are below the frame: the preview (crop_rec Preview_V), the
 * frame lines and the recorded window stay where they were (mlv_lite moves the window up by half of
 * them, as it centres it in the taller buffer).  The line time is unchanged, so the recorded frame's
 * rolling shutter is too.
 * The Small readouts (8mm, 1/3", 1/4": 1104 / 1136 wide) were slow up to 1560 rows, full rate from 1640
 * (1/3": 1560), but past ~1310 rows Canon's preview is corrupted, with or without EDMAC#9 sized to the
 * rows or the EDMAC#24 redirect (V10 tests): they stay at 1072, with crop_rec's AE restart. */
#define FILM_RATE_EXTRA_ROWS_MEDIUM 168     /* 1072 + 168 = 1240 rows */

static inline int film_readout_extra_rows(int ro)
{
    return (ro == FILM_RO_MEDIUM) ? FILM_RATE_EXTRA_ROWS_MEDIUM : 0;
}

static const struct film_readout film_readouts[FILM_RO_COUNT] __attribute__((unused)) =
{
    /* dx / dy: measured with the V9 framing charts (camera locked off, calibrated on CROP MOOD 3x3 3:2);
     * the readouts' own start rows were also moved (crop_rec cmos_new[7], 120-row steps), dx / dy is
     * the rest.  3x3, 1x3 and 2.8K were centred within the measuring error. */
    { 1736, 1160, 90, 217, 1, 720,   0,   0, 0, 0, 0, 0, 0, 0, 0, 0 },  /* 3x3 3:2   (measured on the camera) */
    { 3072, 1308, 15,  64, 1, 720,   0,   0, 0, 0, 0, 0, 0, 0, 0, 0 },  /* 1:1 3K    (measured) */
    { 2560, 1440,  9,  32, 1, 720,  -8,  50, 0, 0, 0, 0, 0, 0, 0, 0 },  /* 1:1 1440p (measured); was 98 rows low, start moved up 120 */
    { 1920, 1280,  3,   8, 1, 720, -38, -20, 0, 0, 0, 0, 0, 0, 0, 0 },  /* 1:1 1280p (measured); was 140 rows low, 38 px right; start up 120 */
    { 2520, 1080,  2,   7, 1, 720,  14, -38, 0, 0, 0, 0, 0, 0, 0, 0 },  /* 1:1 2.5K  (720 / 2520); was 38 rows low, 14 px left */
    { 1736, 2214,  9,  65, 3, 720,   0,   0, 0, 0, 0, 0, 0, 0, 0, 0 },  /* 1x3 2.35:1: squeezed 3x, the camera desqueezes the preview:
                                                 * 5208 columns -> 720 px, 2214 rows -> ~306 lines (centred) */
    { 2160, 1620, 33, 128, 1, 558, -48,  42, 608, 9, 32, 9, 32, 608, 240, 221 },  /* 1:1 4:3 1620p: preview at the 1440p scale, 84 % of the width
                                                 * (crop_rec_preview_fit, LCD and 1080i); was 70 rows low, 40 px
                                                 * right; start up 120 (50 too far), 42 rows is all the room.
                                                 * V10: on HDMI 1080i full 8 % smaller (558 px, 33 / 128; the LCD
                                                 * and the other outputs keep 608 px, 9 / 32), its top on the
                                                 * buffer's first line as before: the readout centre 235 of its
                                                 * lines down, not 256, so the frame line 19 layer lines higher
                                                 * than at 240 (hdmi_cy 221).  Worked out, untested */
    { 2880, 1206,  1,   4, 1, 720, -24,   0, 0, 0, 0, 0, 0, 0, 0, 0 },  /* 1:1 2.8K (Crop Mood "Higher"): 720 / 2880.  It records 1206 rows
                                                 * (not 1226).  Measured 37 px right, 19 rows high; the 2832 wide
                                                 * frame leaves room to move 24 px left (all the room) */
    { 1600, 1280,  3,   8, 1, 600,   8, -20, 720, 3, 8, 0, 0, 0, 0, 0 },  /* 1:1 Narrow (FilmGate): the 1280p rows (same start, same dy).  The
                                                 * columns move only in ~124 px steps (cmos_new[5]); 1536 wide sat
                                                 * ~40 px left (LCD), so 1600 wide (centre 32 px right) and dx 8.
                                                 * Preview (LCD): 600 px wide at 1280p's scale, centred (crop_rec_narrow_fit);
                                                 * over HDMI 1080i full the same (TEST); other HDMI layouts stretched (other_fit_w 720) */
    { 1072, 2090, 451, 2090, 3, 694, 8, -22, 720, 11, 75, 0, 0, 0, 0, 0 },  /* 1x3 Narrow (FilmGate): only the middle 3216
                                                 * sensor columns (first column 8 steps of 124 in, cmos_new[5] 0x220).
                                                 * For the 1x3 frames that are not full width (S16, 16mm, 1").  The
                                                 * line stays at 512 clocks (shorter ones gave pink / black frames on
                                                 * the camera), so the rolling shutter is as before (-1.5 %); it is
                                                 * here for the preview, which can show just these columns.  Preview
                                                 * (LCD): 694 x 478 (2214 rows -> 478 lines), centred (crop_rec_narrow_fit);
                                                 * HDMI 1080i full the same (TEST); other HDMI layouts the stretched 2.35:1 one (other_*).
                                                 * V10: 2090 rows from one row step (120) lower (cmos_new[7] 0xB06, as
                                                 * 1x3 Short).  The 1" frame wanted dy 32 on the old rows (the chart),
                                                 * which is row 1019 of these: the 2046-row frame centred there would
                                                 * start at row -4, so it starts at row 0 (dy -22, 4 rows low).  The
                                                 * frame sat low in the old picture, which was as high as the screen
                                                 * allows; now the picture (LCD 451 lines, HDMI 506 of its 540) is centred
                                                 * with room both ways.  Other HDMI layouts: 2090 rows -> ~306 lines.
                                                 * Worked out, not measured */
    { 1104, 1072, 37,  76, 1, 535,  16, -154, 720, 17, 38, 20, 39, 564, 321, 315 },
                                                /* 1:1 Small (FilmGate V10, 8mm): the Narrow columns 2 steps
                                                 * narrower on each side (cmos_new[5] 0x44C, 248 px in: same centre,
                                                 * so Narrow's dx 8; recorded 11 px left of S8's centre, then 9 px
                                                 * right with 19, which the recorder rounds up to 8 px: 16) and 1072
                                                 * rows (Canon's preview is black under
                                                 * ~1000), starting 2 row steps (240) lower (cmos_new[7] 0xACB): the
                                                 * centre is 136 rows below Narrow's, so dy -20 - 136 = -156, of which
                                                 * -154 fits (2 rows low): the 8mm frame is the top 764 rows
                                                 * (recorded: 3 rows below S8's centre, within the chart's error).
                                                 * Preview: HDMI 1080i full, 1072 rows -> ~480 lines (17 / 38), 495 px
                                                 * wide, centred.  LCD (zoomed): 0.513 lines a row (20 / 39, 564 px
                                                 * wide), so the 392-line frame fits between the bars; the readout
                                                 * runs past the bottom (not shown) and its centre sits on line 321
                                                 * (46 lines down + 1072 x 20 / 78).  The zoom test at 17 / 28 lined
                                                 * up with the recording within a line.  HDMI 1080i full (V10 HDMI
                                                 * zoom): 37 / 76 (535 px), the 372-line frame between the bars, the
                                                 * picture 61 of its lines (54 of the layer's) down: readout centre on
                                                 * line 315.  (Unzoomed it was 17 / 38, 74 lines down, measured centred) */
    { 1136, 1072, 17,  38, 1, 510,   0,  -36, 720, 17, 38, 19, 40, 540, 259, 256 },
                                                /* 1:1 Small 4:3 (FilmGate V10, 1/3"): Small's columns (0x44C) and
                                                 * 32 px wider, so its centre is the 8mm window's (Small's dx 16):
                                                 * dx 0; the first row one step (120) lower than Narrow's (0xACA),
                                                 * 1072 rows: the 828-row frame's centre on 8mm's (Narrow-relative
                                                 * row ~619: 120 + 536 - 37), dy -36.  Preview: HDMI 1080i full as
                                                 * Small (17 / 38, 510 px), the picture 18 of its lines (16 of the
                                                 * layer's) down: readout centre on line 256.  LCD (zoomed): 19 / 40
                                                 * (540 px), the 393-line frame between the bars, 4 lines down:
                                                 * readout centre on line 259 (4 + 1072 x 19 / 80).  Worked out from
                                                 * the 8mm measurements, not measured.  Measured: within the chart's
                                                 * error (the camera moved ~8 px between the 4:3 and 16:9 clips; they
                                                 * sat 6 px either side of S8's centre) */
    { 1104, 1072,  4,   7, 1, 631,  16, -156, 720, 17, 38, 27, 43, 697, 341, 329 },
                                                /* 1:1 Small for 1/4" (FilmGate V10): the Small readout (the same
                                                 * registers and raw size as 8mm), with the 624-row frame's centre
                                                 * on 8mm's (2 rows lower: dy even), so it sits 68 rows below the
                                                 * readout's top.  Its own LCD zoom: 27 / 43 (697 px), the 392-line
                                                 * frame between the bars, 4 lines down: readout centre on line 341.
                                                 * HDMI 1080i full (V10 HDMI zoom): 4 / 7 (631 px; as far as the LV
                                                 * scale goes without enlarging: 135 / 135), the 356-line frame
                                                 * between the bars, 26 lines (23 of the layer's) down: line 329.
                                                 * Worked out, not measured.  Measured: within 2 px */
    { 1600, 1072,  2,   5, 1, 640,   8,  -36, 720, 17, 38, 17, 38, 717, 258, 254 },
                                                /* 1:1 Medium (FilmGate V10, S8): Narrow's columns (so Narrow's dx 8)
                                                 * and 1072 rows (Canon's preview floor, as Small), starting one row
                                                 * step (120) lower than Narrow's (cmos_new[7] 0xACA): Narrow's frame
                                                 * centre (row 620, dy -20) is row 500 of it, dy -36; the 930-row
                                                 * frame is rows 35-965.  LCD: 17 / 38 (717 px; it cannot be shown any
                                                 * smaller, see crop_rec), the 416-line frame centred between the bars
                                                 * (~4 lines under each), 18 lines down: readout centre on line 258.
                                                 * HDMI 1080i full, also scaled (the full 1072 rows would make the frame
                                                 * 416 lines, over the bars): 2 / 5 (640 px), 371 lines, 45 of its
                                                 * lines (40 of the layer's) down: line 254.  Worked out from the Small
                                                 * measurements, not measured */
    { 2080, 1392, 14,  43, 1, 679,  -8,  -36,   0,  0,  0, 15, 43, 718, 269, 265 },
                                                /* 1:1 Large (FilmGate V10, 2/3" 16:9): 1620p's columns (cmos_new[5]
                                                 * 0x344, where the sensor centre is column 1040: 1620p's dx -40), so
                                                 * 2080 wide is centred: dx 0; the first row two steps (240) lower
                                                 * than 1620p's (0xAC9, Narrow's): the sensor centre is row 620 of
                                                 * it (Narrow's dy -20), dy -84 (the chart: -76 sat 8 rows low), rows 40-1184 of
                                                 * 1392 (the rows the preview needs, crop_rec).  Preview as Narrow's:
                                                 * LCD 15 / 43 (718 px), the 399-line frame between the bars, 26
                                                 * lines down: line 269; HDMI 1080i full 14 / 43 (679 px), 373 lines,
                                                 * 43 of its lines (38 of the layer's) down: line 265.  Worked out */
    { 1072, 1880, 81, 376, 3, 694,   8,   72, 720, 9, 65, 81, 376, 694, 230, 230 },
                                                /* 1x3 Short (FilmGate V10, 16mm Actual, S16, 1" 16:9: every 1x3 frame
                                                 * up to 1736 rows): 1x3 Narrow's columns (dx 0)
                                                 * and 1880 rows starting one row step (120) lower (cmos_new[7] 0xB06):
                                                 * 1x3 Narrow's frame centre (its row 1107, dy 0) is row 987 of it,
                                                 * dy 48 (even), the 1736-row frame rows 120-1856.  Preview at 1x3
                                                 * Narrow's scale: LCD 405 lines (81 / 376), 694 px, 27 lines down:
                                                 * readout centre on line 230 (the frame's on 240, as 1x3 Narrow's);
                                                 * HDMI 1080i full 455 of its lines (405 of the layer's), 31 down:
                                                 * line 230.  Other HDMI layouts: 1x3 Narrow's stretched 2.35:1 scale
                                                 * (not centred for these rows: untested).  Worked out, not measured */
    { 2480, 1206, 175, 603, 1, 720,  32,   58, 0, 0, 0, 0, 0, 0, 0, 0 },
                                                /* 1:1 Wide (FilmGate V10, 16mm 2.35:1): 1440p's columns (its centre,
                                                 * dx 0 there, is column 1280: dx 40), 2.8K's rows (2.8K's frame
                                                 * measured 19 rows high, dy 0: the centre is row ~622, dy 20; the
                                                 * 1012-row frame rows 117-1129).  Preview: 2.8K's set-up, the full
                                                 * width (0.290 px a column) and 350 lines (0.290 a row), the readout
                                                 * centred on line 240 (LCD and HDMI).  Worked out, not measured */
    { 2880, 1270, 15,  64, 1, 720, -24,   20, 0, 0, 0, 0, 0, 0, 0, 0 },
                                                /* 1:1 Tall (FilmGate V10, S16 2.35:1): 2.8K's columns and first row
                                                 * (dx -24 as 2.8K's), 1270 rows (exact 23.976; was 1308, 3K's, which
                                                 * gave 23.975): dy 20 keeps the 1204-row frame on the rows it had
                                                 * (rows 52-1256 from the same first row; its centre ~7 rows above the sensor's,
                                                 * 2.8K's frame was 58).  Preview: 3K's 307 lines (15 / 64 a row,
                                                 * 3K's measured) at 2.8K's 720 px: ~6 % squashed vertically.
                                                 * First test: the whole frame shows (no strip), frame lines on the
                                                 * picture, centred top to bottom on both outputs */
};

/* One recording window.  Index 0 is OFF (no film window). */
struct film_frame
{
    const char * name;      /* full name (mlv_lite help text) */
    int w;                  /* recorded width  (pixels) */
    int h;                  /* recorded height (pixels) */
    const char * gate;      /* physical size, for the help text */
    const char * mode;      /* crop_rec 1:1 mode needed */
    const char * frame;     /* text of the Movie menu "Frame" row */
    int readout;            /* FILM_RO_*: the sensor readout it is cut from */
};
/* w is what the file holds; for 1x3 frames the picture is w * 3 wide after desqueezing
 * (see film_frame_desq_w) */

static const struct film_frame film_frames[FILM_FRAME_COUNT] __attribute__((unused)) =
{
    { "OFF",                   0,    0, "",                                  "", "", 0 },
    /* Academy 35 (3x3 readout) */
    { "A35 16:9 Crop",      1696,  954, "Academy 35mm gate width, cropped to 16:9",   "3x3 3:2 1736x1160", "16:9 Crop", FILM_RO_3X3 },
    { "A35 1.85:1 Crop",    1696,  916, "Academy 35mm gate width, cropped to 1.85:1", "3x3 3:2 1736x1160", "1.85:1 Crop", FILM_RO_3X3 },
    { "A35 2.35:1 Crop",    1696,  722, "Academy 35mm gate width, cropped to 2.35:1", "3x3 3:2 1736x1160", "2.35:1 Crop", FILM_RO_3X3 },
    /* Academy 35 anamorphic (same readout, squeezed windows) */
    { "A35 Anamorphic 2x",  1376, 1152, "2x anamorphic gate (1.18:1), full sensor height", "3x3 3:2 1736x1160", "2x 1.18:1", FILM_RO_3X3 },
    { "A35 Anamorphic 1.33x",1536,1152, "1.33x anamorphic gate (4:3)",       "3x3 3:2 1736x1160", "1.33x 4:3", FILM_RO_3X3 },
    /* Super 16: the tall frames in 1x3 (1:1 cannot read that many rows at 24 fps), 2.35:1 at 1:1.
     * 1x3 widths: 968 x 3 = 2904 (gate 2912); heights multiples of 8 (uncompressed alignment) */
    { "Super 16 Actual",     968, 1720, "12.52x7.41mm gate (1x3: 2904x1720 desqueezed)", "1x3 Short 1072x1880", "Actual",      FILM_RO_1X3S },
    { "Super 16 16:9 Crop",  968, 1632, "Super 16 gate width, cropped to 16:9 (1x3)",    "1x3 Short 1072x1880", "16:9 Crop",   FILM_RO_1X3S },
    { "Super 16 1.85:1 Crop",968, 1568, "Super 16 gate width, cropped to 1.85:1 (1x3)",  "1x3 Short 1072x1880", "1.85:1 Crop", FILM_RO_1X3S },
    /* V10: on its own Tall readout (2.8K's columns, 1270 rows: the frame clear of the
     * rows 2.8K's preview did not reach; no more black strip, V10 test).  Before: */
    /* 2.35:1 from the 2.8K readout: 2832x1204 (the readout gives 1206 rows; uncompressed needs a multiple
     * of 4).  12.18 mm wide, 97 % of the 12.52 mm gate and 2.5 % narrower than Actual, so the window can
     * move 24 px left to the sensor centre.  24 / 25 fps, 806 clocks per line (3K: 860) */
    { "Super 16 2.35:1 Crop",2832,1204, "Super 16 gate width (97 %), cropped to 2.35:1","1:1 Tall 2880x1270", "2.35:1 Crop", FILM_RO_TALL },
    /* 16mm: Actual in 1x3 (792 x 3 = 2376, gate 2386), the crops at 1:1 */
    { "16mm Actual",         792, 1736, "10.26x7.49mm gate (1x3: 2376x1736 desqueezed)", "1x3 Short 1072x1880", "Actual",      FILM_RO_1X3S },
    { "16mm 16:9 Crop",     2384, 1340, "16mm gate width, cropped to 16:9",  "1:1 16:9 2560x1440", "16:9 Crop", FILM_RO_1440 },
    { "16mm 1.85:1 Crop",   2384, 1288, "16mm gate width, cropped to 1.85:1","1:1 16:9 2560x1440", "1.85:1 Crop", FILM_RO_1440 },
    /* 16mm 2.35:1 (V10): its own Wide 2480x1206 readout, 18 % less rolling shutter than 1440p */
    { "16mm 2.35:1 Crop",   2384, 1012, "16mm gate width, cropped to 2.35:1","1:1 Wide 2480x1206", "2.35:1 Crop", FILM_RO_WIDE },
    /* Super 8 */
    { "Super 8 Actual",     1344,  930, "5.79x4.01mm gate",                  "1:1 Medium 1600x1072", "Actual", FILM_RO_MEDIUM },
    { "Super 8 16:9 Crop",  1344,  756, "Super 8 gate width, cropped to 16:9","1:1 Medium 1600x1072", "16:9 Crop", FILM_RO_MEDIUM },
    /* 8mm */
    /* 8mm (V10): its own readout, so the preview fills the screen's height */
    { "8mm Actual",         1040,  764, "4.5x3.3mm gate",                    "1:1 Small 1104x1072", "Actual", FILM_RO_SMALL },
    { "8mm 16:9 Crop",      1040,  584, "8mm gate width, cropped to 16:9",   "1:1 Small 1104x1072", "16:9 Crop", FILM_RO_SMALL },
    /* ---- VIDEO standard: video sensor sizes at 1:1 pixel scale (4.30 um per pixel) ---- */
    /* 1" type (13.2 x 8.8 mm, 3:2), in 1x3 (1:1 cannot read that many rows of that width at 24 fps):
     * full width, 1024 x 3 = 3072 (0.01 mm over 13.2 mm) */
    { "1\" Actual",         1024, 2046, "1\" sensor (13.2 x 8.8 mm), 3:2 (1x3: 3072x2046)",            "1x3 Narrow 1072x2090", "Actual",    FILM_RO_1X3N },
    { "1\" 16:9 Crop",      1024, 1728, "1\" sensor width (13.2 mm), cropped to 16:9 (1x3: 3072x1728)", "1x3 Short 1072x1880", "16:9 Crop", FILM_RO_1X3S },
    /* 2/3" (8.8 x 6.6 mm) */
    { "2/3\" 16:9 Crop",    2032, 1144, "2/3\" sensor width (8.8 mm), cropped to 16:9",   "1:1 Large 2080x1392", "16:9 Crop",  FILM_RO_LARGE },
    { "2/3\" 4:3",          2032, 1536, "2/3\" sensor (8.8 x 6.6 mm), 4:3",              "1:1 4:3 2160x1620",   "4:3",        FILM_RO_1620 },
    /* 1/2" (6.4 x 4.8 mm) */
    /* both 1/2" frames use the 1280p readout, so the 16:9 window is as wide as the 4:3 one on the screen (it was cut from 2.5K, which previews smaller) */
    /* 1/2" 16:9 (V10): on Medium (S8's readout, the same columns and sensor centre as Narrow), 1072
     * rows instead of 1280: 16 % less rolling shutter, and the preview at Medium's larger scale */
    { "1/2\" 16:9 Crop",    1472,  828, "1/2\" sensor width (6.4 mm), cropped to 16:9",   "1:1 Medium 1600x1072", "16:9 Crop", FILM_RO_MEDIUM },
    { "1/2\" 4:3",          1472, 1104, "1/2\" sensor (6.4 x 4.8 mm), 4:3",              "1:1 Narrow 1600x1280", "4:3", FILM_RO_NARROW },
    /* 1/3" (4.8 x 3.6 mm) */
    { "1/3\" 16:9 Crop",    1104,  620, "1/3\" sensor width (4.8 mm), cropped to 16:9",   "1:1 Small 4:3 1136x1072", "16:9 Crop", FILM_RO_SMALL43 },
    { "1/3\" 4:3",          1104,  828, "1/3\" sensor (4.8 x 3.6 mm), 4:3",              "1:1 Small 4:3 1136x1072", "4:3", FILM_RO_SMALL43 },
    /* 1/4" (3.6 x 2.7 mm) */
    { "1/4\" 16:9 Crop",     832,  468, "1/4\" sensor width (3.6 mm), cropped to 16:9",   "1:1 Small 1104x1072", "16:9 Crop", FILM_RO_SMALL14 },
    { "1/4\" 4:3",           832,  624, "1/4\" sensor (3.6 x 2.7 mm), 4:3",              "1:1 Small 1104x1072", "4:3", FILM_RO_SMALL14 },
    /* ---- CROP MOOD standard: the legacy Crop Mood modes that span the full sensor width ---- */
    /* 3x3: whole sensor, binned 3x3; frames cut from the 3:2 readout (48 fps: the 738-row one).
     * 1736 wide (the full readout; a multiple of 8, not 16, like the original Crop Mood presets) */
    { "Crop Mood 3x3 3:2",   1736, 1152, "full sensor width, 3x3 binning, 3:2",    "3x3 3:2 1736x1160", "3:2",    FILM_RO_3X3 },
    { "Crop Mood 3x3 16:9",  1736,  976, "full sensor width, 3x3 binning, 16:9",   "3x3 3:2 1736x1160", "16:9",   FILM_RO_3X3 },
    { "Crop Mood 3x3 1.85:1",1736,  936, "full sensor width, 3x3 binning, 1.85:1", "3x3 3:2 1736x1160", "1.85:1", FILM_RO_3X3 },
    { "Crop Mood 3x3 2.35:1",1736,  736, "full sensor width, 3x3 binning, 2.35:1", "3x3 3:2 1736x1160", "2.35:1", FILM_RO_3X3 },
    /* 1x3: full sensor width, 3 columns binned (desqueeze 3x horizontally: 5208x2214) */
    { "Crop Mood 1x3 2.35:1",1736, 2214, "full sensor width, 1x3 binning (desqueeze 3x to 5208x2214)", "1x3 2.35:1 1736x2214", "2.35:1", FILM_RO_1X3 },
};

/* The Film Formats: the first FILM_FILM_COUNT are the FILM standard, the rest the VIDEO
 * standard (video sensor sizes).  Each owns 'count' consecutive entries of film_frames[]
 * starting at 'first' (its "Frame" choices). */
struct film_format
{
    const char * name;      /* Movie menu "Film Format" row */
    const char * label;     /* bottom bar */
    int first;              /* index of its first frame in film_frames[] (never 0) */
    int count;              /* number of Frame choices */
};

static const struct film_format film_formats[FILM_FORMAT_COUNT] __attribute__((unused)) =
{
    { "Academy 35mm",   "A35",     1, 3 },
    { "A35 Anamorphic", "A35-ANA", 4, 2 },
    { "S16",            "S16",     6, 4 },
    { "16mm",           "16mm",   10, 4 },
    { "S8",             "S8",     14, 2 },
    { "8mm",            "8mm",    16, 2 },
    /* VIDEO standard */
    { "1\"",            "1\"",    18, 2 },
    { "2/3\"",          "2/3\"",  20, 2 },
    { "1/2\"",          "1/2\"",  22, 2 },
    { "1/3\"",          "1/3\"",  24, 2 },
    { "1/4\"",          "1/4\"",  26, 2 },
    /* CROP MOOD standard */
    { "3x3",            "3x3",    28, 4 },
    { "1x3",            "1x3",    32, 1 },
};

/* index into film_frames[] for a Film Format and a Frame choice (out-of-range input is clamped) */
static inline int film_frame_index(int fmt, int frame)
{
    if (fmt < 0) fmt = 0;
    if (fmt >= FILM_FORMAT_COUNT) fmt = FILM_FORMAT_COUNT - 1;
    if (frame < 0) frame = 0;
    if (frame >= film_formats[fmt].count) frame = film_formats[fmt].count - 1;
    return film_formats[fmt].first + frame;
}

/* picture width after desqueezing (1x3 frames are stored 3x narrower) */
static inline int film_frame_desq_w(int idx)
{
    return film_frames[idx].w * film_readouts[film_frames[idx].readout].bin_x;
}

static inline int film_is_video(int fmt)
{
    return fmt >= FILM_FILM_COUNT && fmt < FILM_CM_FIRST;
}

/* CROP MOOD standard (legacy full-width 3x3 / 1x3 modes) */
static inline int film_is_cm(int fmt)
{
    return fmt >= FILM_CM_FIRST;
}

/* the standard a Film Format belongs to: 0 = FILM, 1 = VIDEO, 2 = CROP MOOD */
static inline int film_standard(int fmt)
{
    return film_is_cm(fmt) ? 2 : film_is_video(fmt) ? 1 : 0;
}

/* first Film Format and number of formats of a standard (0, 1, 2) */
static inline int film_standard_first(int std)
{
    return std == 2 ? FILM_CM_FIRST : std == 1 ? FILM_FILM_COUNT : 0;
}

static inline int film_standard_count(int std)
{
    return std == 2 ? FILM_FORMAT_COUNT - FILM_CM_FIRST : std == 1 ? FILM_VIDEO_COUNT : FILM_FILM_COUNT;
}

/* Next / previous Film Format, staying inside the current standard: FILM formats cycle
 * among themselves, VIDEO sizes among themselves and CROP MOOD modes among themselves, so the quick menu never has to page
 * through all the lists.  dir < 0 steps back, otherwise forward. */
static inline int film_step(int fmt, int dir)
{
    int base = film_standard_first(film_standard(fmt));
    int n = film_standard_count(film_standard(fmt));
    int pos = fmt - base + (dir < 0 ? -1 : 1);
    if (pos < 0) pos = n - 1;
    if (pos >= n) pos = 0;
    return base + pos;
}

/* does a Film Format have a Frame choice cut from this readout? */
static inline int film_format_has_readout(int fmt, int readout)
{
    for (int i = 0; i < film_formats[fmt].count; i++)
        if (film_frames[film_formats[fmt].first + i].readout == readout)
            return 1;
    return 0;
}

/* Which Film Format and Frame does a sensor readout mean?
 *   readout  FILM_RO_*, or -1 when the camera is in some other mode
 *   cur_fmt / cur_frame  the saved choice: kept whenever it can use this readout, so
 *            readouts shared by several formats (A35 / A35 Anamorphic, 8mm / 1/4", the
 *            video sizes) remember which one was picked
 * Returns the Film Format (or -1) and stores the Frame choice in *frame_out. */
static inline int film_pick(int readout, int cur_fmt, int cur_frame, int * frame_out)
{
    int fmt = -1;

    *frame_out = 0;
    if (readout < 0 || readout >= FILM_RO_COUNT)
        return -1;

    if (cur_fmt >= 0 && cur_fmt < FILM_FORMAT_COUNT && film_format_has_readout(cur_fmt, readout))
        fmt = cur_fmt;
    else
        for (int i = 0; i < FILM_FORMAT_COUNT && fmt < 0; i++)
            if (film_format_has_readout(i, readout))
                fmt = i;

    if (fmt < 0)
        return -1;

    if (fmt == cur_fmt && cur_frame >= 0 && cur_frame < film_formats[fmt].count &&
        film_frames[film_formats[fmt].first + cur_frame].readout == readout)
    {
        *frame_out = cur_frame;
        return fmt;
    }

    for (int i = 0; i < film_formats[fmt].count; i++)
    {
        if (film_frames[film_formats[fmt].first + i].readout == readout)
        {
            *frame_out = i;
            break;
        }
    }
    return fmt;
}

/* Height rule for a recording window w pixels wide (bpp = bits per pixel in the file):
 * lossless frames only need an even height; uncompressed frames must be a multiple of
 * 16 bytes (the EDMAC rule), which fixes the height step from the width in bytes.
 * Used by mlv_lite for every window; every entry of film_frames[] is already aligned,
 * so for the film formats this returns h unchanged (tests/film_tests.c checks that). */
static inline int film_align_height(int w, int h, int max_h, int bpp, int compressed)
{
    if (h > max_h)
        h = max_h;

    if (compressed)
        return h & ~1;

    switch ((w * bpp / 8) % 8)
    {
        case 0:  return h & ~1;
        case 4:  return h & ~3;
        case 2:
        case 6:  return h & ~7;
        default: return h & ~15;
    }
}

/* Which frame was a clip recorded with?  Found from the size in the file (the playback info card
 * shows the format and frame instead of the size).  The width must match; the height may be up to
 * 15 rows short (film_align_height), the nearest frame wins.  0 = no Film Format frame has this size.
 * tests/film_tests.c checks that every frame is found from its own size. */
static inline int film_frame_by_size(int w, int h)
{
    int best = 0;
    for (int i = 1; i < FILM_FRAME_COUNT; i++)
        if (film_frames[i].w == w && h <= film_frames[i].h && h > film_frames[i].h - 16)
            if (!best || film_frames[i].h < film_frames[best].h)
                best = i;
    return best;
}

/* the Film Format a frame belongs to (-1 for OFF) */
static inline int film_format_of_frame(int idx)
{
    for (int f = 0; f < FILM_FORMAT_COUNT; f++)
        if (idx >= film_formats[f].first && idx < film_formats[f].first + film_formats[f].count)
            return f;
    return -1;
}

#endif
