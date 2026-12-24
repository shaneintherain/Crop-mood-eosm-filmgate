/* V10 Face Focus (Focus Assist > Face Focus): the decisions, kept apart from the drawing so the
 * tests in tests/ can check them on a computer.
 *
 * The face is found by pico (src/picornt.c, a few times a second, on a half-size copy of the Live
 * View picture).  Here:
 *  - face_track_update: the face frame, steadied (half way to each new finding) and held for
 *    FACE_HOLD_MS when a finding is missed, so it does not blink;
 *  - eye_meter_update: how sharp the eyes are.  How much detail eyes show in focus depends on the
 *    face and the light, so, like Boxes (Tripod), the eye band is judged against its own recent
 *    sharpest and softest: the meter shows the score against its recent best, and focus is
 *    confirmed when it is near that best (FACE_NEAR) and the best is clearly above the softest
 *    (FACE_SWING): the eyes have been seen to sharpen.  The memory forgets FACE_FORGET points a
 *    second, and starts again with each new face.
 */
#ifndef _FACE_FOCUS_H_
#define _FACE_FOCUS_H_

#ifndef FACE_HOLD_MS
#define FACE_HOLD_MS 700        /* a face not found for this long is gone */
#endif
#ifndef FACE_SWING
#define FACE_SWING   12
#endif
#ifndef FACE_NEAR
#define FACE_NEAR    4
#endif
#ifndef FACE_FORGET
#define FACE_FORGET  1       /* slow: 4 a second let the best sink with a slow pull past the sharpest */
#endif
#define FACE_HYST    2          /* confirmed stays until this much further off */

struct face_track
{
    int on;                     /* a face is shown */
    int x, y, s;                /* its centre and size (screen pixels) */
    int last_seen;              /* when it was last found */
    int fresh;                  /* a new face (not the one before): the eye memory starts again */
};

static inline int face_abs(int v) { return v < 0 ? -v : v; }

/* found: a face this pass (x, y, s); not found: hold it a moment, then drop it */
static inline void face_track_update(struct face_track * f, int found, int x, int y, int s, int t)
{
    f->fresh = 0;
    if (found)
    {
        int same = f->on && face_abs(x - f->x) < f->s / 2 && face_abs(y - f->y) < f->s / 2 &&
                   s * 2 > f->s && s < f->s * 2;
        if (same)
        {
            f->x = (f->x + x + 1) / 2;
            f->y = (f->y + y + 1) / 2;
            f->s = (f->s + s + 1) / 2;
        }
        else
        {
            f->x = x; f->y = y; f->s = s;
            f->fresh = 1;
        }
        f->on = 1;
        f->last_seen = t;
    }
    else if (f->on && t - f->last_seen > FACE_HOLD_MS)
    {
        f->on = 0;
    }
}

/* where the eyes are, from the face frame (pico's square: eyes at 13% above its centre, 19% each
 * side): the band measured for sharpness, and the two marks */
static inline void face_eye_band(int x, int y, int s, int * bx, int * by, int * bw, int * bh)
{
    int ey = y - s * 13 / 100;
    *bx = x - s * 38 / 100;  *bw = s * 76 / 100;
    *by = ey - s * 9 / 100;  *bh = s * 18 / 100;
}
static inline void face_eye_marks(int x, int y, int s, int * lx, int * rx, int * ey)
{
    *ey = y - s * 13 / 100;
    *lx = x - s * 19 / 100;
    *rx = x + s * 19 / 100;
}

struct eye_meter
{
    int valid;
    int sm8;                    /* the eye band's score, smoothed, 1/8 points */
    int best8, low8;            /* its sharpest and softest lately */
    int mem_t;
    int confirmed;              /* the eyes are as sharp as they have been, and that is clearly sharp */
    int fill;                   /* 0..100: the score against its recent best */
};

static inline void eye_meter_reset(struct eye_meter * m) { m->valid = 0; m->confirmed = 0; m->fill = 0; }

static inline void eye_meter_update(struct eye_meter * m, int score, int t)
{
    int v8 = score * 8;
    if (!m->valid)
    {
        m->valid = 1;
        m->sm8 = m->best8 = m->low8 = v8;
        m->mem_t = t;
    }
    else
    {
        m->sm8 = (m->sm8 + v8) / 2;
        int dt = t - m->mem_t;
        if (dt < 0 || dt > 2000) dt = 0;
        m->mem_t = t;
        int fall8 = dt * FACE_FORGET * 8 / 1000;
        int v = m->sm8;
        m->best8 = (v >= m->best8) ? v : (m->best8 - fall8 > v ? m->best8 - fall8 : v);
        m->low8  = (v <= m->low8)  ? v : (m->low8 + fall8 < v ? m->low8 + fall8 : v);
    }
    int v = (m->sm8 + 4) / 8, b = (m->best8 + 4) / 8, l = (m->low8 + 4) / 8;
    int h = m->confirmed ? FACE_HYST : 0;
    m->confirmed = v > 0 && b - l >= FACE_SWING - h && b - v <= FACE_NEAR + h;
    m->fill = b > 0 ? v * 100 / b : 0;
    if (m->fill > 100) m->fill = 100;
}

#endif
