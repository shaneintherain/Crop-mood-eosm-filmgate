/* Face Focus decisions (src/face-focus.h): the face frame held and steadied, and the eye meter that
 * confirms focus when the eyes are as sharp as they have been lately (and that is clearly sharp). */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../src/face-focus.h"

static int fails = 0;
#define CHECK(c, ...) do { if (!(c)) { printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); fails++; } } while (0)

static void test_track(void)
{
    struct face_track f;
    memset(&f, 0, sizeof(f));
    int t = 0;
    face_track_update(&f, 1, 300, 200, 120, t);
    CHECK(f.on && f.fresh && f.x == 300 && f.s == 120, "first finding taken as it is");
    face_track_update(&f, 1, 310, 204, 130, t += 300);
    CHECK(f.on && !f.fresh && f.x == 305 && f.y == 202 && f.s == 125, "the same face: half way (%d,%d,%d)", f.x, f.y, f.s);
    face_track_update(&f, 0, 0, 0, 0, t += 300);
    CHECK(f.on, "one miss: still shown");
    face_track_update(&f, 0, 0, 0, 0, t += 300);
    CHECK(f.on, "600 ms without: still shown");
    face_track_update(&f, 0, 0, 0, 0, t += 300);
    CHECK(!f.on, "900 ms without: gone");
    face_track_update(&f, 1, 300, 200, 120, t += 300);
    face_track_update(&f, 1, 500, 200, 120, t += 300);
    CHECK(f.fresh && f.x == 500, "another face across the frame: a new one, not averaged");
}

static void test_meter(void)
{
    struct eye_meter m;
    eye_meter_reset(&m);
    int t = 0;
    /* steady, never racked: no confirmation however sharp (nothing to compare with) */
    for (int k = 0; k < 10; k++) eye_meter_update(&m, 58, t += 300);
    CHECK(!m.confirmed && m.fill == 100, "never racked: not confirmed (fill %d)", m.fill);
    /* racked away: the eyes go soft */
    for (int k = 0; k < 8; k++) eye_meter_update(&m, 20, t += 300);
    CHECK(!m.confirmed && m.fill < 60, "racked away: fill %d", m.fill);
    /* and back: confirmed at the top */
    for (int k = 0; k < 4; k++) eye_meter_update(&m, 58, t += 300);
    CHECK(m.confirmed && m.fill >= 95, "racked back to sharp: confirmed (fill %d)", m.fill);
    /* past the sharpest: the confirmation goes */
    for (int k = 0; k < 4; k++) eye_meter_update(&m, 47, t += 300);
    CHECK(!m.confirmed, "11 points softer: not confirmed (fill %d)", m.fill);
    /* back up: confirmed again */
    for (int k = 0; k < 4; k++) eye_meter_update(&m, 57, t += 300);
    CHECK(m.confirmed, "back to the sharpest: confirmed");
    /* a smooth face whose eyes reach only 40 (racked from 15): still confirmed - its own best */
    eye_meter_reset(&m);
    for (int k = 0; k < 6; k++) eye_meter_update(&m, 15, t += 300);
    for (int k = 0; k < 6; k++) eye_meter_update(&m, 40, t += 300);
    CHECK(m.confirmed, "a low-detail face at its own best: confirmed");
    /* a long time at the top while the memory forgets: stays confirmed (best follows it) */
    for (int k = 0; k < 40; k++) eye_meter_update(&m, 40, t += 300);
    CHECK(m.fill == 100, "held at the top: fill %d", m.fill);
}

static void test_band(void)
{
    int bx, by, bw, bh, lx, rx, ey;
    face_eye_band(300, 200, 100, &bx, &by, &bw, &bh);
    face_eye_marks(300, 200, 100, &lx, &rx, &ey);
    CHECK(ey == 187 && lx == 281 && rx == 319, "eye marks %d %d %d", lx, rx, ey);
    CHECK(bx <= lx - 8 && bx + bw >= rx + 8 && by < ey && by + bh > ey, "the band covers both eyes");
}

int main(void)
{
    test_track();
    test_meter();
    test_band();
    printf("face_tests: %s\n", fails ? "FAILED" : "all passed");
    if (fails) printf("%d face test(s) failed\n", fails);
    return fails ? 1 : 0;
}
