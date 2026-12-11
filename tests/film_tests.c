/* Tests for src/film-formats.h (the Film Format table) - run on a computer, see tests/run.sh */
#include <stdio.h>
#include <string.h>
#include "film-formats.h"

#define ABS_DIFF(a, b) ((a) > (b) ? (a) - (b) : (b) - (a))
#define COUNT(x) ((int)(sizeof(x) / sizeof((x)[0])))
static int failures = 0, checks = 0;
#define CHECK(cond, ...) do { checks++; if (!(cond)) { failures++; printf("FAIL: " __VA_ARGS__); printf("\n"); } } while (0)

/* sensor readouts named in the 'mode' column: "...  WxH ..." */
static int readout_of(const char * mode, int * w, int * h)
{
    char buf[128];
    snprintf(buf, sizeof(buf), "%s", mode);
    for (char * t = strtok(buf, " "); t; t = strtok(NULL, " "))
        if (sscanf(t, "%dx%d", w, h) == 2 && *w >= 640)
            return 1;
    return 0;
}

int main(void)
{
    /* table shape */
    CHECK(COUNT(film_frames) == FILM_FRAME_COUNT, "film_frames[] has %d entries, FILM_FRAME_COUNT says %d", COUNT(film_frames), FILM_FRAME_COUNT);
    CHECK(COUNT(film_formats) == FILM_FORMAT_COUNT, "film_formats[] has %d entries, FILM_FORMAT_COUNT says %d", COUNT(film_formats), FILM_FORMAT_COUNT);
    CHECK(film_frames[0].w == 0 && film_frames[0].h == 0 && !strcmp(film_frames[0].name, "OFF"), "entry 0 must be OFF");

    /* each Film Format owns a run of frames; together they cover entries 1..N-1 exactly once */
    int next = 1;
    for (int f = 0; f < FILM_FORMAT_COUNT; f++)
    {
        CHECK(film_formats[f].first == next, "format %d (%s) starts at %d, expected %d", f, film_formats[f].name, film_formats[f].first, next);
        CHECK(film_formats[f].count >= 1 && film_formats[f].count <= 4, "format %d has %d frames (the saved setting stores 2 bits per format: 1..4)", f, film_formats[f].count);
        CHECK(film_formats[f].name[0] && film_formats[f].label[0], "format %d needs a name and a label", f);
        next += film_formats[f].count;
    }
    CHECK(next == FILM_FRAME_COUNT, "formats cover %d entries, table has %d", next, FILM_FRAME_COUNT);

    /* every frame: sensible size, aligned, fits the readout named in 'mode', all texts filled in */
    for (int i = 1; i < FILM_FRAME_COUNT; i++)
    {
        const struct film_frame * fr = &film_frames[i];
        int rw = 0, rh = 0;
        CHECK(fr->w > 0 && fr->h > 0, "frame %d (%s): empty size", i, fr->name);
        /* multiples of 16; the full-width CROP MOOD frames are 1736 (a multiple of 8, like the original presets) */
        /* multiples of 8 (mlv_lite rounds to 8); 1:1 frames multiples of 16 */
        CHECK(fr->w % 8 == 0, "frame %d (%s): width %d is not a multiple of 8", i, fr->name, fr->w);
        if (fr->w == 1736)
            CHECK(i >= film_formats[FILM_CM_FIRST].first, "frame %d (%s): only CROP MOOD frames may be 1736 wide", i, fr->name);
        else if (film_readouts[fr->readout].bin_x != 3 && fr->readout != FILM_RO_3X3)   /* 3x3: A35 crops 1704, as 1736 */
            CHECK(fr->w % 16 == 0, "frame %d (%s): width %d is not a multiple of 16", i, fr->name, fr->w);
        CHECK(fr->h % 2 == 0, "frame %d (%s): height %d is odd", i, fr->name, fr->h);
        CHECK(fr->name[0] && fr->gate[0] && fr->mode[0] && fr->frame[0], "frame %d has an empty text", i);
        CHECK(readout_of(fr->mode, &rw, &rh), "frame %d (%s): no readout size in '%s'", i, fr->name, fr->mode);
        CHECK(fr->w <= rw && fr->h <= rh, "frame %d (%s): %dx%d does not fit the %dx%d readout", i, fr->name, fr->w, fr->h, rw, rh);
        /* the readout number must be the one the 'mode' text names */
        CHECK(fr->readout >= 0 && fr->readout < FILM_RO_COUNT, "frame %d (%s): bad readout number %d", i, fr->name, fr->readout);
        if (fr->readout >= 0 && fr->readout < FILM_RO_COUNT)
        {
            CHECK(film_readouts[fr->readout].w == rw && film_readouts[fr->readout].h == rh,
                  "frame %d (%s): readout table says %dx%d, 'mode' text says %dx%d", i, fr->name,
                  film_readouts[fr->readout].w, film_readouts[fr->readout].h, rw, rh);
            CHECK(fr->w <= film_readouts[fr->readout].w && fr->h <= film_readouts[fr->readout].h,
                  "frame %d (%s): does not fit its readout", i, fr->name);
        }
    }

    /* frames of one format that share a readout share the width (only the height / crop differs);
     * a format may mix readouts (S16, 16mm: tall frames in 1x3, the rest at 1:1), then the
     * desqueezed widths agree within 1 % (or the frame is a 4:3 cut of a 3:2 sensor: 1" 4:3) */
    for (int f = 0; f < FILM_FORMAT_COUNT; f++)
        for (int k = 1; k < film_formats[f].count; k++)
        {
            int ia = film_formats[f].first, ib = film_formats[f].first + k;
            const struct film_frame * a = &film_frames[ia];
            const struct film_frame * b = &film_frames[ib];
            CHECK(!strcmp(a->mode, b->mode) == (a->readout == b->readout), "format %s: mode text and readout disagree", film_formats[f].name);
            if (f == 1) continue;                       /* anamorphic: 2x and 1.33x have different squeezed widths */
            if (strstr(b->frame, "4:3 Crop") != NULL)   /* 4:3 cut of a 3:2 sensor (1"): narrower on purpose */
                continue;
            if (a->readout == b->readout)
                CHECK(a->w == b->w, "format %s: frames have different widths", film_formats[f].name);
            else if (strstr(b->frame, "4:3") == NULL)
                /* S16 2.35:1 (2.8K) is 2.5 % narrower on purpose: the room centres it on the sensor */
                CHECK(ABS_DIFF(film_frame_desq_w(ia), film_frame_desq_w(ib)) * 100 <= film_frame_desq_w(ia) * (b->readout == FILM_RO_TALL ? 3 : 1),
                      "format %s: desqueezed widths %d and %d differ", film_formats[f].name, film_frame_desq_w(ia), film_frame_desq_w(ib));
        }

    /* the two standards */
    CHECK(FILM_FILM_COUNT == 6 && FILM_VIDEO_COUNT == 5 && FILM_FORMAT_COUNT == 13, "6 FILM + 5 VIDEO + 2 CROP MOOD formats expected");
    CHECK(!film_is_video(0) && !film_is_video(5) && film_is_video(6) && film_is_video(10) && !film_is_video(11) && !film_is_video(12), "film_is_video boundaries");
    CHECK(!film_is_cm(10) && film_is_cm(11) && film_is_cm(12), "film_is_cm boundaries");
    CHECK(film_standard(0) == 0 && film_standard(6) == 1 && film_standard(11) == 2, "film_standard");
    /* CROP MOOD: full sensor width only (3x3 and 1x3 both read 1736 columns = 5208 / 3) */
    for (int f = FILM_CM_FIRST; f < FILM_FORMAT_COUNT; f++)
        for (int k = 0; k < film_formats[f].count; k++)
            CHECK(film_frames[film_formats[f].first + k].w == 1736, "CROP MOOD frame %s is not full width", film_frames[film_formats[f].first + k].name);
    CHECK(film_formats[11].count == 4 && film_formats[12].count == 1, "CROP MOOD: 3x3 has 3:2 / 16:9 / 1.85:1 / 2.35:1, 1x3 has 2.35:1");
    CHECK(film_frames[film_formats[12].first].readout == FILM_RO_1X3, "1x3 uses the 1x3 readout");
    for (int f = FILM_FILM_COUNT; f < FILM_CM_FIRST; f++)
        for (int k = 0; k < film_formats[f].count; k++)
        {
            const struct film_frame * fr = &film_frames[film_formats[f].first + k];
            /* video sizes are 16:9, 4:3, 3:2 (1" Actual), 1.85:1 or 2.35:1 */
            int r1000 = film_frame_desq_w(film_formats[f].first + k) * 1000 / fr->h;
            CHECK((r1000 > 1740 && r1000 < 1790) || (r1000 > 1320 && r1000 < 1355) || (r1000 > 1490 && r1000 < 1510) ||
                  (r1000 > 1840 && r1000 < 1870) || (r1000 > 2330 && r1000 < 2360),
                  "video frame %s: odd aspect ratio %d/1000", fr->name, r1000);
            /* none of them may need more than the physical sensor: 4.30 um per pixel (1" type is 13.2 mm = 3069 px;
             * 1" 16:9 in 1x3 is 1024 x 3 = 3072, 0.01 mm over) */
            CHECK(film_frame_desq_w(film_formats[f].first + k) <= 3072, "video frame %s wider than a 1\" sensor", fr->name);
        }
    /* the sensor widths, in order (largest first) */
    for (int f = FILM_FILM_COUNT + 1; f < FILM_CM_FIRST; f++)
        CHECK(film_frame_desq_w(film_formats[f].first) < film_frame_desq_w(film_formats[f - 1].first),
              "video size %s is not smaller than %s", film_formats[f].name, film_formats[f - 1].name);

    /* film_step(): the quick menu never leaves the selected standard */
    for (int f = 0; f < FILM_FORMAT_COUNT; f++)
        for (int dir = -1; dir <= 1; dir += 2)
        {
            int n = f;
            for (int i = 0; i < 2 * FILM_FORMAT_COUNT; i++)
            {
                n = film_step(n, dir);
                CHECK(n >= 0 && n < FILM_FORMAT_COUNT && film_standard(n) == film_standard(f),
                      "film_step from %d (dir %d) left its standard: %d", f, dir, n);
            }
            /* a full lap through the standard visits every format of it exactly once */
            int seen = 0, count = film_standard_count(film_standard(f));
            n = f;
            for (int i = 0; i < count; i++) { n = film_step(n, dir); seen |= 1 << n; }
            CHECK(n == f && __builtin_popcount(seen) == count, "film_step lap from %d (dir %d) does not cover the standard", f, dir);
        }
    CHECK(film_step(5, 1) == 0 && film_step(0, -1) == 5, "FILM list wraps A35 <-> 8mm");
    CHECK(film_step(10, 1) == 6 && film_step(6, -1) == 10, "VIDEO list wraps 1\" <-> 1/4\"");
    CHECK(film_step(11, 1) == 12 && film_step(12, 1) == 11 && film_step(11, -1) == 12, "CROP MOOD list: 3x3 <-> 1x3");

    /* film_pick(): readout -> format and frame */
    {
        int fr;
        CHECK(film_pick(-1, 0, 0, &fr) == -1, "no readout -> no format");
        CHECK(film_pick(FILM_RO_COUNT, 0, 0, &fr) == -1, "bad readout -> no format");
        /* the saved choice is kept whenever it can use the readout */
        CHECK(film_pick(FILM_RO_3X3, 1, 1, &fr) == 1 && fr == 1, "A35-ANA frame 1 is kept");
        CHECK(film_pick(FILM_RO_3X3, 0, 2, &fr) == 0 && fr == 2, "A35 frame 2 is kept");
        /* V10: 8mm has its own readout (Small); Narrow no longer serves it */
        CHECK(film_pick(FILM_RO_SMALL, 5, 1, &fr) == 5 && fr == 1, "8mm 16:9 is kept on Small");
        CHECK(film_pick(FILM_RO_SMALL, 4, 0, &fr) == 5 && fr == 0, "Small from S8 -> 8mm Actual");
        CHECK(film_pick(FILM_RO_NARROW, 5, 1, &fr) == 8 && fr == 1, "Narrow from 8mm -> 1/2\" (V10: only 1/2\" is on Narrow)");
        CHECK(film_pick(FILM_RO_MEDIUM, 5, 1, &fr) == 4 && fr == 0, "Medium from 8mm -> S8 Actual");
        CHECK(film_pick(FILM_RO_MEDIUM, 4, 1, &fr) == 4 && fr == 1, "S8 16:9 is kept on Medium");
        CHECK(film_pick(FILM_RO_NARROW, 8, 1, &fr) == 8 && fr == 1, "1/2\" 4:3 is kept on Narrow");
        CHECK(film_pick(FILM_RO_SMALL43, 9, 1, &fr) == 9 && fr == 1, "1/3\" 4:3 is kept on Small 4:3");
        CHECK(film_pick(FILM_RO_NARROW, 9, 1, &fr) == 8 && fr == 1, "Narrow from 1/3\" -> 1/2\" (1/3\" has its own readout)");
        CHECK(film_pick(FILM_RO_SMALL43, 5, 0, &fr) == 9 && fr == 0, "Small 4:3 from 8mm -> 1/3\" 16:9");
        CHECK(film_pick(FILM_RO_SMALL14, 10, 1, &fr) == 10 && fr == 1, "1/4\" 4:3 is kept on Small for 1/4\"");
        CHECK(film_pick(FILM_RO_SMALL, 10, 1, &fr) == 5 && fr == 0, "Small (8mm's) from 1/4\" -> 8mm Actual");
        /* a stored frame from another readout is repaired */
        CHECK(film_pick(FILM_RO_NARROW, 7, 0, &fr) == 8 && fr == 1, "2/3\" cannot use Narrow: first format that can (1/2\")");
        CHECK(film_pick(FILM_RO_MEDIUM, 8, 0, &fr) == 8 && fr == 0, "1/2\" 16:9 is kept on Medium");
        CHECK(film_pick(FILM_RO_WIDE, 3, 3, &fr) == 3 && fr == 3, "16mm 2.35:1 is kept on Wide");
        CHECK(film_pick(FILM_RO_1440, 3, 3, &fr) == 3 && fr == 1, "16mm on 1440p: saved 2.35:1 repaired to 16:9");
        CHECK(film_pick(FILM_RO_WIDE, 3, 1, &fr) == 3 && fr == 3, "16mm on Wide: saved 16:9 repaired to 2.35:1");
        CHECK(film_pick(FILM_RO_NARROW, 8, 0, &fr) == 8 && fr == 1, "1/2\" on Narrow: saved 16:9 repaired to 4:3");
        CHECK(film_pick(FILM_RO_MEDIUM, 8, 1, &fr) == 8 && fr == 0, "1/2\" on Medium: saved 4:3 repaired to 16:9");
        CHECK(film_pick(FILM_RO_LARGE, 7, 5, &fr) == 7 && fr == 0, "2/3\" on Large must be its 16:9 frame (it has no other)");
        CHECK(film_pick(FILM_RO_1440, 7, 0, &fr) != 7, "2/3\" no longer uses 1440p (V10: Large)");
        /* a format that cannot use the readout is replaced by the first one that can */
        CHECK(film_pick(FILM_RO_TALL, 3, 0, &fr) == 2 && fr == 3, "Tall from 16mm -> S16 2.35:1");
        CHECK(film_pick(FILM_RO_TALL, 9, 0, &fr) == 2 && fr == 3, "Tall from 1/3\" -> S16 2.35:1 (the only Tall frame)");
        CHECK(film_pick(FILM_RO_TALL, 2, 0, &fr) == 2 && fr == 3, "S16 on Tall: saved 1x3 frame repaired to 2.35:1");
        CHECK(film_pick(FILM_RO_28K, 2, 3, &fr) == -1, "2.8K is not a film format any more (S16 2.35:1 moved to Tall)");
        CHECK(film_pick(FILM_RO_1X3S, 2, 2, &fr) == 2 && fr == 2, "S16 1.85:1 (1x3) is kept on the 1x3 Short readout");
        CHECK(film_pick(FILM_RO_1X3S, 3, 2, &fr) == 3 && fr == 0, "16mm on 1x3 Short: saved 1:1 frame repaired to Actual");
        CHECK(film_pick(FILM_RO_1X3N, 3, 0, &fr) != 3, "16mm Actual is no longer on 1x3 Narrow");
        CHECK(film_pick(FILM_RO_1X3S, 6, 1, &fr) == 6 && fr == 1, "1\" 16:9 is kept on the 1x3 Short readout");
        CHECK(film_pick(FILM_RO_1X3N, 6, 1, &fr) == 6 && fr == 0, "1\" on 1x3 Narrow: saved 16:9 repaired to Actual");
        CHECK(film_pick(FILM_RO_1620, 7, 0, &fr) == 7 && fr == 1, "1620p -> 2/3\" 4:3");
        CHECK(film_pick(FILM_RO_LARGE, 7, 1, &fr) == 7 && fr == 0, "Large from 2/3\" 4:3 -> 2/3\" 16:9");
        CHECK(film_pick(FILM_RO_NARROW, 2, 0, &fr) == 8 && fr == 1, "Narrow from S16 -> 1/2\"");
        CHECK(film_pick(FILM_RO_SMALL43, 9, 0, &fr) == 9 && fr == 0, "Small 4:3 keeps 1/3\" 16:9");
        CHECK(film_pick(FILM_RO_3X3, 11, 2, &fr) == 11 && fr == 2, "CROP MOOD 3x3 2.35:1 is kept on the 3x3 readout");
        CHECK(film_pick(FILM_RO_3X3, 12, 0, &fr) == 0 && fr == 0, "3x3 readout from 1x3 -> A35");
        CHECK(film_pick(FILM_RO_1X3N, 0, 0, &fr) == 6 && fr == 0, "1x3 Narrow readout from A35 -> 1\" Actual (the only frame on it)");
        CHECK(film_pick(FILM_RO_1X3S, 0, 0, &fr) == 2 && fr == 0, "1x3 Short readout from A35 -> S16 Actual (first format with it)");
        CHECK(film_pick(FILM_RO_1X3, 0, 0, &fr) == 12 && fr == 0, "full-width 1x3 readout from A35 -> CROP MOOD 1x3 (the only one on it)");
        CHECK(film_pick(FILM_RO_1X3, 2, 0, &fr) == 12 && fr == 0, "full-width 1x3 readout from S16 -> CROP MOOD 1x3 (S16 is on Narrow now)");
        CHECK(film_pick(FILM_RO_1X3, 12, 0, &fr) == 12 && fr == 0, "CROP MOOD 1x3 is kept on the 1x3 readout");
        /* every frame of every format maps back to itself */
        for (int f = 0; f < FILM_FORMAT_COUNT; f++)
            for (int k = 0; k < film_formats[f].count; k++)
            {
                int ro = film_frames[film_formats[f].first + k].readout;
                int got = film_pick(ro, f, k, &fr);
                CHECK(got == f && fr == k, "frame %d of format %d does not map back to itself (got %d/%d)", k, f, got, fr);
            }
        /* the window offsets (dx / dy) keep every frame inside its readout */
        for (int i = 1; i < FILM_FRAME_COUNT; i++)
        {
            const struct film_readout * ro = &film_readouts[film_frames[i].readout];
            CHECK(2 * (ro->dx < 0 ? -ro->dx : ro->dx) <= ro->w - film_frames[i].w &&
                  2 * (ro->dy < 0 ? -ro->dy : ro->dy) <= ro->h - film_frames[i].h,
                  "frame %s: window offset %d,%d leaves the readout", film_frames[i].name, ro->dx, ro->dy);
        }
        /* no readout is left without a format, except 3K (S16 2.35:1 moved to 2.8K) and 1280p / 2.5K
         * (their frames moved to Narrow): plain crop_rec modes again */
        for (int ro = 0; ro < FILM_RO_COUNT; ro++)
            if (ro != FILM_RO_3K && ro != FILM_RO_1280 && ro != FILM_RO_25K && ro != FILM_RO_28K)
                CHECK(film_pick(ro, 0, 0, &fr) >= 0, "readout %d belongs to no format", ro);
        CHECK(film_pick(FILM_RO_3K, 2, 3, &fr) == -1, "3K is not a film format any more");
        CHECK(film_pick(FILM_RO_1280, 4, 0, &fr) == -1, "1280p is not a film format any more");
        CHECK(film_pick(FILM_RO_25K, 9, 0, &fr) == -1, "2.5K is not a film format any more");
    }

    /* black-bar scale: pixel scale on the 720x480 layer, window always fits the layer */
    for (int i = 1; i < FILM_FRAME_COUNT; i++)
    {
        const struct film_readout * ro = &film_readouts[film_frames[i].readout];
        int nw = film_frames[i].w * 720 / ro->w;
        int nh = film_frames[i].h * ro->kn / ro->kd;
        CHECK(nw <= 720 && nh <= 480, "frame %d (%s): bars %dx%d do not fit the 720x480 layer", i, film_frames[i].name, nw, nh);
    }

    /* film_frame_index: right entry, clamps bad input */
    for (int f = 0; f < FILM_FORMAT_COUNT; f++)
        for (int k = 0; k < film_formats[f].count; k++)
        {
            int idx = film_frame_index(f, k);
            CHECK(idx == film_formats[f].first + k && idx >= 1 && idx < FILM_FRAME_COUNT, "film_frame_index(%d,%d) = %d", f, k, idx);
        }
    CHECK(film_frame_index(-5, 0) == film_formats[0].first, "negative format is clamped");
    CHECK(film_frame_index(99, 0) == film_formats[FILM_FORMAT_COUNT - 1].first, "huge format is clamped");
    CHECK(film_frame_index(3, 99) == film_formats[3].first + film_formats[3].count - 1, "huge frame is clamped to the last frame of the format");
    CHECK(film_frame_index(3, -1) == film_formats[3].first, "negative frame is clamped");

    /* the "Recorded Size" shown in the menu must be exactly what is written:
     * film_align_height() must leave every film frame unchanged, for every data format */
    static const int bpps[] = { 14, 12, 10 };
    for (int i = 1; i < FILM_FRAME_COUNT; i++)
        if (i != film_formats[FILM_CM_FIRST + 1].first)   /* CROP MOOD 1x3: mlv_lite records the readout itself, not a window */
        for (int c = 0; c < 2; c++)
            for (int b = 0; b < 3; b++)
            {
                int h = film_align_height(film_frames[i].w, film_frames[i].h, 4000, bpps[b], c);
                CHECK(h == film_frames[i].h, "frame %d (%s): %s %d-bit would be recorded at height %d, menu says %d",
                      i, film_frames[i].name, c ? "lossless" : "uncompressed", bpps[b], h, film_frames[i].h);
            }

    /* the alignment rule itself: result never taller than asked, and uncompressed frames
     * always satisfy the 16-byte rule (width in bytes * height) */
    static const int widths[] = { 640, 960, 1280, 1344, 1600, 1696, 1736, 1920, 2240, 2384, 2560, 2880, 2912, 3072, 3520, 4096 };
    for (int wi = 0; wi < COUNT(widths); wi++)
        for (int b = 0; b < 3; b++)
            for (int h = 100; h <= 1500; h++)
            {
                int r = film_align_height(widths[wi], h, 4000, bpps[b], 0);
                CHECK(r <= h && r > h - 16, "w=%d bpp=%d h=%d -> %d (too far from h)", widths[wi], bpps[b], h, r);
                CHECK((widths[wi] * bpps[b] / 8 * r) % 16 == 0, "w=%d bpp=%d h=%d -> %d breaks the 16-byte rule", widths[wi], bpps[b], h, r);
                int rc = film_align_height(widths[wi], h, 4000, bpps[b], 1);
                CHECK(rc == (h & ~1), "lossless w=%d h=%d -> %d, expected even", widths[wi], h, rc);
            }
    CHECK(film_align_height(1696, 954, 900, 14, 1) == 900, "max height is respected");

    /* playback info card: every frame is found from its recorded size (also when the height was
     * aligned a few rows down), and belongs to the format that owns it */
    for (int i = 1; i < FILM_FRAME_COUNT; i++)
    {
        CHECK(film_frame_by_size(film_frames[i].w, film_frames[i].h) == i, "frame %d (%s) is not found from its size %dx%d", i, film_frames[i].name, film_frames[i].w, film_frames[i].h);
        CHECK(film_frame_by_size(film_frames[i].w, film_frames[i].h - 8) == i, "frame %d (%s) is not found 8 rows short", i, film_frames[i].name);
        int f = film_format_of_frame(i);
        CHECK(f >= 0 && i >= film_formats[f].first && i < film_formats[f].first + film_formats[f].count, "frame %d has no format", i);
    }
    CHECK(film_frame_by_size(1920, 1080) == 0, "a size that is no film frame gives 0");
    CHECK(film_format_of_frame(0) == -1, "OFF has no format");

    printf("film_tests: %d checks, %d failed\n", checks, failures);
    return failures != 0;
}
