/**
 
 */

/*
 * Copyright (C) 2013 Magic Lantern Team
 * 
 * This program is free software; you can redistribute it and/or
 * modify it under the terms of the GNU General Public License
 * as published by the Free Software Foundation; either version 2
 * of the License, or (at your option) any later version.
 * 
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 * 
 * You should have received a copy of the GNU General Public License
 * along with this program; if not, write to the
 * Free Software Foundation, Inc.,
 * 51 Franklin Street, Fifth Floor,
 * Boston, MA  02110-1301, USA.
 */

#include <module.h>
#include <dryos.h>
#include <property.h>
#include <propvalues.h>
#include <bmp.h>
#include <beep.h>
#include <menu.h>
#include <config.h>
#include <cropmarks.h>
#include <edmac.h>
#include <raw.h>
#include <zebra.h>
#include <util.h>
#include <timer.h>
#include <shoot.h>

#include <string.h>

#include "../ime_base/ime_base.h"
#include "../trace/trace.h"
#include "../mlv_rec/mlv.h"
#include "../file_man/file_man.h"
#include "../lv_rec/lv_rec.h"
#include "../raw_twk/raw_twk.h"
#include "../silent/lossless.h"
#include "console.h"
#include <film-formats.h>
#include "gallery.h"
#include <ltc-decode.h>
#include <imgconv.h>

/* uncomment for live debug messages */
//~ #define trace_write(trace, fmt, ...) { printf(fmt, ## __VA_ARGS__); printf("\n"); msleep(500); }

#define MAX_PATH                 100

/* declare the video.bmp we have added */
/* icon from: http://www.softicons.com/free-icons/system-icons/touch-of-gold-icons-by-skingcito/video-black-icon */
EXTLD(video_bmp);


/* only works if the raw_rec/mlv_rec module has its config variable non-static */
static int video_enabled_dummy = 0;
extern int WEAK_FUNC(video_enabled_dummy) raw_video_enabled;
extern int WEAK_FUNC(video_enabled_dummy) mlv_video_enabled;

static char *movie_filename_dummy = "";
extern char *WEAK_FUNC(movie_filename_dummy) raw_movie_filename;
extern char *WEAK_FUNC(movie_filename_dummy) mlv_movie_filename;

static int raw_exposure_adjust_dummy = 0;
extern int WEAK_FUNC(raw_exposure_adjust_dummy) raw_exposure_adjust;

static int res_x = 0;
static int res_y = 0;
static int frame_count = 0;
static int frame_size = 0;
static int bits_per_pixel = 0;
static unsigned int fps1000 = 0; /* used for RAW playback */

static volatile uint32_t mlv_play_render_abort = 0;
static volatile uint32_t mlv_play_rendering = 0;
static volatile uint32_t mlv_play_stopfile = 0;

/* gallery (V10): while it is on screen the render and OSD tasks stand aside (they say so in the
 * *_ack flags); MENU during playback asks to go back to it */
static volatile uint32_t mlv_play_in_gallery = 0;
static volatile uint32_t mlv_play_gal_osd_ack = 0;
static volatile uint32_t mlv_play_gal_render_ack = 0;
static volatile uint32_t mlv_play_return_to_gallery = 0;

static CONFIG_INT("play.quality", mlv_play_quality, 0); /* range: 0-1, RAW_PREVIEW_* in raw.h  */
static CONFIG_INT("play.exact_fps", mlv_play_exact_fps, 1);   /* V10: always 1 (no button) */

static int mlv_play_zoom = 0;
static int mlv_play_zoom_x_pct = 0;
static int mlv_play_zoom_y_pct = 0;

static uint32_t mlv_play_trace_ctx = TRACE_ERROR;

/* OSD menu items */
#define MLV_PLAY_MENU_IDLE    0
#define MLV_PLAY_MENU_FADEIN  1
#define MLV_PLAY_MENU_FADEOUT 2
#define MLV_PLAY_MENU_SHOWN   3
#define MLV_PLAY_MENU_HIDDEN  4


static uint32_t mlv_play_osd_state = MLV_PLAY_MENU_IDLE;
static int32_t mlv_play_osd_x = 360;
static int32_t mlv_play_osd_y = 0;
static uint32_t mlv_play_render_timestep = 10;
static uint32_t mlv_play_idle_timestep = 1000;
static uint32_t mlv_play_osd_force_redraw = 0;
static uint32_t mlv_play_osd_idle = 1000;
static uint32_t mlv_play_osd_item = 0;
static uint32_t mlv_play_paused = 0;
static uint32_t mlv_play_info = 1;
static uint32_t mlv_play_timer_stop = 1;
static uint32_t mlv_play_frames_skipped = 0;

/* V10: scrubbing.  The dial (and the << >> buttons) ask for a frame; the reader jumps there. */
static volatile int32_t mlv_play_seek_target = 0;     /* the frame asked for */
static volatile uint32_t mlv_play_seek_req = 0;       /* counts requests ... */
static volatile uint32_t mlv_play_seek_done = 0;      /* ... and the ones the reader has carried out */
static volatile uint32_t mlv_play_seek_gen = 0;       /* changes on every jump: frames queued before it are stale */
static volatile int32_t mlv_play_pos_frame = -1;      /* the frame on screen (0 = first), -1 = none yet */
static volatile int32_t mlv_play_pos_total = 0;       /* frames in the clip */
static volatile uint32_t mlv_play_pos_fps1000 = 0;    /* its frame rate x 1000 */
#define mlv_play_seek_pending() (mlv_play_seek_req != mlv_play_seek_done)

/* this structure is used to build the mlv_xref_t table */
typedef struct 
{
    uint64_t    frameTime;
    uint64_t    frameOffset;
    uint16_t    fileNumber;
    uint16_t    frameType;
} frame_xref_t;

typedef struct
{
    char fullPath[MAX_PATH];
    uint32_t fileSize;
    uint32_t timestamp;
} playlist_entry_t;


#define SCREEN_MSG_LEN  64

typedef struct 
{
    char topLeft[SCREEN_MSG_LEN];
    char topRight[SCREEN_MSG_LEN];
    char botLeft[SCREEN_MSG_LEN];
    char botRight[SCREEN_MSG_LEN];
} screen_msg_t;

/* File name without the folder ("A:/DCIM/100CANON/M08-1805.MLV" -> "M08-1805.MLV"). */
static const char *mlv_play_short_name(const char *path)
{
    const char *name = path;

    for (const char *c = path; *c; c++)
    {
        if (*c == '/' || *c == '\\')
        {
            name = c + 1;
        }
    }
    return name;
}

/* The bit depth the clip was shot at.  With lossless (LJ92) recording the file always holds
 * 14-bit samples, so bits_per_pixel says 14 whatever was picked; the 10 / 11 / 12-bit modes
 * (analog gain) are told apart by their white level instead: 2870 / 3692 / 5336 (crop_rec,
 * raw_lv_settings_still_valid); 14-bit is ~15000-16383. */
static int mlv_play_bit_depth(int bits_per_pixel, int white_level)
{
    if (bits_per_pixel == 14 && white_level > 0)
    {
        if (white_level <= 3300) return 10;
        if (white_level <= 4500) return 11;
        if (white_level <= 8000) return 12;
    }
    return bits_per_pixel;
}

/* Clip-info card, second line: the Film Format and frame the clip was shot in ("S16 16:9",
 * "A35 2.35:1", "3X3 3:2"; for an "Actual" gate its aspect ratio as well), found from the
 * recorded size.  Sizes that are no Film Format frame (other modes, older clips) show as WxH. */
static void mlv_play_format_text(char *out, int len, int w, int h)
{
    int idx = film_frame_by_size(w, h);
    int fmt = film_format_of_frame(idx);

    if (!idx || fmt < 0)
    {
        snprintf(out, len, "%dx%d", w, h);
        return;
    }

    char frame[32];
    snprintf(frame, sizeof(frame), "%s", film_frames[idx].frame);
    char *crop = strstr(frame, " Crop");
    if (crop) *crop = 0;

    if (!strcmp(frame, "Actual") && film_frames[idx].h)
    {
        int r100 = (film_frame_desq_w(idx) * 100 + film_frames[idx].h / 2) / film_frames[idx].h;
        snprintf(out, len, "%s %s %d.%02d:1", film_formats[fmt].label, frame, r100 / 100, r100 % 100);
    }
    else
    {
        snprintf(out, len, "%s %s", film_formats[fmt].label, frame);
    }

    for (char *c = out; *c; c++)
        if (*c >= 'a' && *c <= 'z')
            *c += 'A' - 'a';
}

/* Frame rate the clip was shot at: "23.98 FPS", "25 FPS" (empty when the file does not say) */
static void mlv_play_fps_text(char *out, int len, uint32_t nom, uint32_t denom)
{
    out[0] = 0;
    if (!nom || !denom || nom > 1000000) return;

    uint32_t fps1000 = (nom * 1000 + denom / 2) / denom;
    if (fps1000 % 1000 == 0)
        snprintf(out, len, "%d FPS", (int)(fps1000 / 1000));
    else
    {
        uint32_t f100 = (fps1000 + 5) / 10;
        snprintf(out, len, "%d.%02d FPS", (int)(f100 / 100), (int)(f100 % 100));
    }
}

/* Clip the bottom-left text so it never runs into the frame counter on the right.
 * Whatever does not fit is cut off at the end (the file name comes first, so it stays). */
static void mlv_play_fit_left(char *left, const char *right)
{
    int avail = 720 - bmp_string_width(FONT_MED, (char *)right) - 24;
    int len = strlen(left);

    while (len > 4 && bmp_string_width(FONT_MED, left) > avail)
    {
        left[--len] = 0;
    }
}

/* ---------------------------------------------------------------------------------
 * Playback look: dark rounded info card on top, rounded control bar at the bottom,
 * sky-blue capsule on the selected button.  Drawing only - the controls themselves
 * (mlv_play_osd_* below) are untouched.  Only fixed Canon palette entries are used.
 * Everything is drawn with bmp_fill() rows, which clips to the screen by itself.
 * --------------------------------------------------------------------------------- */
/* Canon's PLAY mode has its own colour table: the menu blues (navy/sky entries) come out
 * pale gray there (seen on a real EOS M).  The basic black and white entries look the same
 * in every mode, so the bar uses those: black pill, white text, white selection capsule. */
#define PB_NAVY     COLOR_BLACK
#define PB_SKY      COLOR_WHITE
#define PB_TEXT     COLOR_WHITE
#define PB_DIM      COLOR_WHITE
#define PB_TRACK    2      /* extra pixels between letters */
/* refined look (test): the selected button is a solid orange capsule with black content,
 * secondary text in grey.  Not yet confirmed that Canon's PLAY palette keeps these colours. */
#define PB_SEL      COLOR_ORANGE
#define PB_SEL_TEXT COLOR_BLACK
#define PB_GREY     UI_UNIT

static int pb_isqrt(int v)
{
    int r = 0;
    while ((r + 1) * (r + 1) <= v) r++;
    return r;
}

/* filled rectangle with rounded corners, row by row */
static void pb_round_rect(int x, int y, int w, int h, int r, int color)
{
    if (w <= 0 || h <= 0) return;
    if (r > h / 2) r = h / 2;
    if (r > w / 2) r = w / 2;

    for (int j = 0; j < h; j++)
    {
        int inset = 0;
        int dy2 = -1;                       /* twice the distance to the corner circle's centre row */

        if (j < r)           dy2 = 2 * (r - j) - 1;
        else if (j >= h - r) dy2 = 2 * (j - (h - r)) + 1;

        if (dy2 >= 0)
        {
            inset = r - pb_isqrt((4 * r * r - dy2 * dy2) / 4);
        }
        bmp_fill(color, x + inset, y + j, w - 2 * inset, 1);
    }
}

/* text with a little extra space between the letters */
static int pb_text_width(const char *s)
{
    char c[2] = { 0, 0 };
    int w = 0;

    for (; *s; s++)
    {
        c[0] = *s;
        w += bmp_string_width(FONT_MED, c) + PB_TRACK;
    }
    return w > 0 ? w - PB_TRACK : 0;
}

static void pb_text(int x, int y, const char *s, int fg, int bg)
{
    char c[2] = { 0, 0 };

    for (; *s; s++)
    {
        c[0] = *s;
        bmp_printf(FONT(FONT_MED, fg, bg), x, y, "%s", c);
        x += bmp_string_width(FONT_MED, c) + PB_TRACK;
    }
}

/* small shapes for the transport buttons; "s" is the half height */
static void pb_triangle(int cx, int cy, int s, int dir, int color)
{
    int wdt = s + s / 2;
    int x0 = cx - wdt / 2;

    for (int i = 0; i <= wdt; i++)
    {
        int half = s * (wdt - i) / wdt;
        int x = (dir > 0) ? x0 + i : x0 + wdt - i;
        bmp_fill(color, x, cy - half, 1, 2 * half + 1);
    }
}

enum { PB_TEXT_BUTTON = 0, PB_PREV, PB_PAUSE, PB_PLAY, PB_NEXT };

static void pb_icon(int kind, int cx, int cy, int s, int color)
{
    switch (kind)
    {
        case PB_PREV:
            pb_triangle(cx - s / 2 - 1, cy, s, -1, color);
            pb_triangle(cx + s / 2 + 3, cy, s, -1, color);
            break;
        case PB_NEXT:
            pb_triangle(cx - s / 2 - 3, cy, s, 1, color);
            pb_triangle(cx + s / 2 + 1, cy, s, 1, color);
            break;
        case PB_PAUSE:
            bmp_fill(color, cx - s * 2 / 3 - 1, cy - s, s / 2 + 2, 2 * s + 1);
            bmp_fill(color, cx + s / 6 + 1,     cy - s, s / 2 + 2, 2 * s + 1);
            break;
        case PB_PLAY:
            pb_triangle(cx, cy, s, 1, color);
            break;
    }
}

/* Turn the text of a control ("<<", "||", "fast", "Del", "[delete? 3s]") into what is drawn:
 * a transport icon, or the word in capitals. */
static int pb_button_label(const char *msg, char *out, int out_len)
{
    int n = 0;

    out[0] = 0;

    if (!strcmp(msg, "<<")) return PB_PREV;
    if (!strcmp(msg, ">>")) return PB_NEXT;
    if (!strcmp(msg, "||")) return PB_PAUSE;
    if (!strcmp(msg, "|>")) return PB_PLAY;

    if (!strcmp(msg, "Del"))
    {
        msg = "Delete";
    }

    for (; *msg && n < out_len - 1; msg++)
    {
        char c = *msg;
        if (c == '[' || c == ']') continue;          /* "[delete? 3s]" -> "DELETE? 3S" */
        if (c >= 'a' && c <= 'z') c -= 'a' - 'A';
        out[n++] = c;
    }
    out[n] = 0;
    return PB_TEXT_BUTTON;
}

/* the info card's box (used by mlv_play_draw_info and mlv_play_info_card_missing) */
#define PB_CARD_X0  14
#define PB_CARD_X1  (720 - 14)      /* the 720x480 canvas (over HDMI os.x_max is wider and cut the card's right end) */
#define PB_CARD_Y0  10
#define PB_CARD_H   (2 * font_med.height + 21)

/* Is the card's background gone?  Three points of it that never have text on them. */
static int mlv_play_info_card_missing(void)
{
    int mid = PB_CARD_Y0 + PB_CARD_H / 2;
    return bmp_getpixel(PB_CARD_X0 + 6, mid) != COLOR_BG ||
           bmp_getpixel(PB_CARD_X1 - 7, mid) != COLOR_BG ||
           bmp_getpixel(360, PB_CARD_Y0 + 3) != COLOR_BG;
}

/* info card at the top: date + lens on the first line, file + frame counter on the second.
 * "clear" = repaint the card background too (otherwise only the text is refreshed). */
static void mlv_play_draw_info(screen_msg_t *m, int clear)
{
    int fh = font_med.height;
    int x0 = PB_CARD_X0;
    int x1 = PB_CARD_X1;
    int y0 = PB_CARD_Y0;
    int ty1 = y0 + 9;
    int ty2 = ty1 + fh + 3;
    int card_h = PB_CARD_H;
    int grey = FONT(FONT_MED, PB_GREY, COLOR_BG);
    int white = FONT(FONT_MED, PB_TEXT, COLOR_BG);

    if (clear)
    {
        bmp_fill(COLOR_EMPTY, 0, 0, 720, y0 + card_h + 4);
        pb_round_rect(x0, y0, x1 - x0, card_h, 12, COLOR_BG);
    }

    /* first line: date on the left, lens on the right, both small grey labels */
    bmp_printf(grey, x0 + 18, ty1, "%s", m->topLeft);
    bmp_printf(grey | FONT_ALIGN_RIGHT, x1 - 18, ty1, "%s", m->topRight);

    /* second line: clip name in white, then its details in grey (split at the first double space) */
    {
        char name[SCREEN_MSG_LEN];
        snprintf(name, sizeof(name), "%s", m->botLeft);
        char *details = strstr(name, "  ");
        if (details)
        {
            *details = 0;
            details += 2;
        }
        int w = bmp_printf(white, x0 + 18, ty2, "%s", name);
        if (details && *details)
            bmp_printf(grey, x0 + 18 + w + 12, ty2, "%s", details);
    }

    /* frame counter on the right: current frame in white, " / total" in grey.  Cleared to
     * the width of the biggest counter of this clip, so a shorter number leaves nothing behind. */
    {
        char cur[SCREEN_MSG_LEN];
        char total[SCREEN_MSG_LEN];
        char widest[SCREEN_MSG_LEN];
        snprintf(cur, sizeof(cur), "%s", m->botRight);
        char *slash = strchr(cur, '/');
        total[0] = 0;
        if (slash)
        {
            snprintf(total, sizeof(total), " / %s", slash + 1);
            *slash = 0;
        }
        snprintf(widest, sizeof(widest), "%s", slash ? slash + 1 : cur);
        int tw = bmp_string_width(grey, total);
        int cw = bmp_string_width(white, cur);
        int ww = bmp_string_width(white, widest);
        int right = x1 - 18;
        bmp_fill(COLOR_BG, right - tw - ww, ty2, ww - cw, fh);
        bmp_printf(white, right - tw - cw, ty2, "%s", cur);
        if (total[0])
            bmp_printf(grey, right - tw, ty2, "%s", total);
    }
}

/* the card with its background, prepared off screen (no flicker) */
static void mlv_play_draw_info_full(screen_msg_t *m)
{
    BMP_LOCK
    (
        bmp_idle_copy(0,1);
        bmp_draw_to_idle(1);
        mlv_play_draw_info(m, 1);
        bmp_draw_to_idle(0);
        bmp_idle_copy(1,0);
    )
}

typedef struct 
{
    uint32_t frameSize;
    void *frameBuffer;
    void *frameBufferAligned;
    screen_msg_t messages;
    uint16_t xRes;
    uint16_t yRes;
    uint8_t  yBinSkip;
    uint8_t  xBinSkip;
    uint16_t bitDepth;
    uint16_t blackLevel;
    uint16_t whiteLevel;
    int32_t  frameIndex;    /* V10: which frame of the clip (0 = first), for the timeline */
} frame_buf_t;

/* set up two queues - one with empty buffers and one with buffers to render */
static struct msg_queue *mlv_play_queue_empty;
static struct msg_queue *mlv_play_queue_render;
static struct msg_queue *mlv_play_queue_osd;
static struct msg_queue *mlv_play_queue_fps;

/* queue for playlist item submits by scanner tasks */
static struct msg_queue *mlv_playlist_queue;
static struct msg_queue *mlv_playlist_scan_queue;
static playlist_entry_t *mlv_playlist = NULL;
static uint32_t mlv_playlist_entries = 0;

static char mlv_play_next_filename[MAX_PATH];
static char mlv_play_current_filename[MAX_PATH];
static playlist_entry_t mlv_playlist_next(playlist_entry_t current);
static playlist_entry_t mlv_playlist_prev(playlist_entry_t current);
static void mlv_playlist_delete(playlist_entry_t current);
static void mlv_playlist_build(uint32_t priv);
static uint32_t mlv_play_should_stop();
static volatile int mlv_play_canon_play_pending = 0;   /* PLAY key passed on to Canon */
static volatile int mlv_play_osd_running = 0;

/* microsecond durations for one frame */
static uint32_t mlv_play_frame_div_pos = 0;
static uint32_t mlv_play_frame_dividers[3];


static void mlv_play_flush_queue(struct msg_queue *queue)
{
    uint32_t messages = 0;

    msg_queue_count(queue, &messages);
    while(messages > 0)
    {
        uint32_t tmp_buf = 0;
        msg_queue_receive(queue, &tmp_buf, 0);
        msg_queue_count(queue, &messages);
    }
}

static void mlv_play_next()
{
    playlist_entry_t current;
    playlist_entry_t next;
    
    strncpy(current.fullPath, mlv_play_current_filename, sizeof(current.fullPath));
    
    next = mlv_playlist_next(current);
    
    if(strlen(next.fullPath))
    {
        strncpy(mlv_play_next_filename, next.fullPath, sizeof(mlv_play_next_filename));
        mlv_play_stopfile = 1;
        mlv_play_paused = 0;
    }
}

static void mlv_play_prev()
{
    playlist_entry_t current;
    playlist_entry_t next;
    
    strncpy(current.fullPath, mlv_play_current_filename, sizeof(current.fullPath));
    
    next = mlv_playlist_prev(current);
    
    if(strlen(next.fullPath))
    {
        strncpy(mlv_play_next_filename, next.fullPath, sizeof(mlv_play_next_filename));
        mlv_play_stopfile = 1;
        mlv_play_paused = 0;
    }
}

static void mlv_play_progressbar(int pct, char *msg)
{
    static int last_pct = -1;
    int border = 4;
    int height = 40;
    int width = 720 - 100;

    int x = (720 - width) / 2;
    int y = (480 - height) / 2;

    if(pct == 0)
    {
        bmp_fill(COLOR_BLACK, x, y - font_med.height - border, width, font_med.height);
        bmp_fill(COLOR_WHITE, x, y, width, height);
        bmp_fill(COLOR_BLACK, x + border - 1, y + border - 1, width - 2 * (border - 1), height - 2 * (border - 1));
        last_pct = -1;
    }
    
    if(last_pct != pct)
    {
        bmp_fill(COLOR_BLUE, x + border, y + border, ((width - 2 * border) * pct) / 100, height - 2 * border);
        bmp_printf(FONT_MED, x, y - font_med.height - border, msg);
        last_pct = pct;
    }
}

/* call with positive duration and some string => print it for a while, then clear it */
/* call with 0 duration and some string => print it without clearing */
/* call with 0 duration and null string => just clear it */
static void mlv_play_show_dlg(uint32_t duration, char *string)
{
    uint32_t width = 500;
    uint32_t height = 128 + 20;
    uint32_t pos_y = (480 - height) / 2;
    uint32_t pos_x = (720 - width) / 2;
    struct bmp_file_t *icon = NULL;
    
    if (string)
    {
        icon = bmp_load_ram((uint8_t *)LDVAR(video_bmp), LDLEN(video_bmp), 0);
        
        bmp_fill(COLOR_BG, pos_x, pos_y, width, height);
        
        /* redraw 4 times in case it gets overdrawn */
        for(int loop = 0; loop < 4; loop++)
        {
            if(icon)
            {
                bmp_draw_scaled_ex(icon, pos_x + 10, pos_y + 10, 128, 128, 0);
            }
            else
            {
                bmp_printf(FONT_CANON, pos_x + 10, pos_y + 10 - font_med.height / 2, "[X]");
            }
            
            bmp_printf(FONT_CANON, pos_x + 128 + 20, pos_y + (128 / 2) - 16, string);
            msleep(duration / 10);
        }
        
        free(icon);
    }
    
    if (duration || !string)
    {
        bmp_fill(COLOR_EMPTY, pos_x, pos_y, width, height);
    }
}

/* run deletion in the same task as playback, to sync with file closing etc */
static int mlv_play_delete_requested = 0;

static void mlv_play_delete_request()
{
    mlv_play_delete_requested = 1;
    mlv_play_show_dlg(0, "Stopping...");
}

/* returns 1 on success, 0 on failure */
static int mlv_play_delete_work(char *filename)
{
    uint32_t size = 0;
    uint32_t state = 0;
    uint32_t seq_number = 0;
    char current_ext[4];
    char current_file[128];
    
    /* original extension, to be used as read-only */
    const char* main_ext = filename + strlen(filename) - 3;
    
    trace_write(mlv_play_trace_ctx, "[Delete] Delete request for: '%s'", filename);
    
    strncpy(current_file, filename, sizeof(current_file));
    
    /* file does not exist. the specified base file must exist, so abort */
    if(FIO_GetFileSize(filename, &size))
    {
        trace_write(mlv_play_trace_ctx, "  Does not exist!");
        return 0;
    }
    
    int is_mlv = streq(main_ext, "MLV") || streq(main_ext, "mlv");
    
    while (1)
    {
        switch(state)
        {
            case 0:
                /* try to delete main file */
                strcpy(current_ext, main_ext);
                break;

            case 1:
                /* try to delete index file */
                if (is_mlv)
                {
                    strcpy(current_ext, "IDX");
                }
                else
                {
                    /* index files are only used on MLVs, skip for other files */
                    state++;
                    continue;
                }
                break;
                
            case 2:
                /* the gallery thumbnail (.MTH), if there is one */
                if (is_mlv)
                {
                    strcpy(current_ext, "MTH");
                }
                else
                {
                    state++;
                    continue;
                }
                break;

            case 3:
                /* try to delete chunk files */
                snprintf(current_ext, 4, "X%02d", seq_number);
                current_ext[0] = main_ext[0];
                break;
                
            case 4:
                /* next chunk file */
                if(seq_number >= 99)
                {
                    /* that would be the hundreth chunk, so lets say that was it */
                    state++;
                }
                else
                {
                    /* increase chunk counter and delete next file */
                    seq_number++;
                    state--;
                }
                continue;
                
            case 5:
                /* we are done */
                return 1;
        }

        for(int drive = 0; drive < 2; drive++)
        {
            /* set extension */
            strcpy(&current_file[strlen(current_file) - 3], current_ext);
            
            /* set drive letter */
            current_file[0] = drive ? 'A' : 'B';
            
            if (!is_mlv)
            {
                if (current_file[0] != filename[0])
                {
                    /* non-MLV files can't be spanned, do not delete the file with the same name from the other card */
                    trace_write(mlv_play_trace_ctx, "[Delete] Skip drive: '%s'", current_file);
                    continue;
                }
            }
            
            trace_write(mlv_play_trace_ctx, "[Delete] Next file: '%s'", current_file);
            
            /* check if file exists */
            if(FIO_GetFileSize(current_file, &size))
            {
                if (state == 0 && current_file[0] == filename[0])
                {
                    trace_write(mlv_play_trace_ctx, "[Delete] main file does not exist '%s'", current_file);
                    return 0;
                }
                continue;
            }

            trace_write(mlv_play_trace_ctx, "  existing, deleting");
            
            /* if existing, try to delete and set fail flag if that doesnt work */
            if(FIO_RemoveFile(current_file))
            {
                trace_write(mlv_play_trace_ctx, "  FAILED");
                return 0;
            }
            else
            {
                trace_write(mlv_play_trace_ctx, "  deleted");
            }
        }
        
        /* if there was no failure in deleting the file, next state */
        state++;
    }
    
    return 1;
}

static int mlv_play_delete()
{
    playlist_entry_t current;
    playlist_entry_t next;
    playlist_entry_t prev;
    
    /* save the currently played file */
    strncpy(current.fullPath, mlv_play_current_filename, sizeof(current.fullPath));
    
    /* check next/prev */
    next = mlv_playlist_next(current);
    prev = mlv_playlist_prev(current);
    
    /* remove the currently played from the playlist */
    mlv_playlist_delete(current);

    /* delete the files */
    int ok = mlv_play_delete_work(current.fullPath);
    trace_write(mlv_play_trace_ctx, "[Delete] returned %s", ok ? "success" : "FAILURE");

    /* check which of the files is available and play it */
    if(strlen(next.fullPath))
    {
        strncpy(mlv_play_next_filename, next.fullPath, sizeof(mlv_play_next_filename));
    }
    else if(strlen(prev.fullPath))
    {
        strncpy(mlv_play_next_filename, prev.fullPath, sizeof(mlv_play_next_filename));
    }
    else
    {
        /* if none is available, just stop playback */
        mlv_play_render_abort = 1;
    }
    
    return ok;
}

static void mlv_play_delete_if_requested()
{
    if (mlv_play_delete_requested)
    {
        mlv_play_show_dlg(0, "Deleting...");
        int ok = mlv_play_delete();
        mlv_play_show_dlg(3000, ok ? "Deleted." : "Delete failed.");
        mlv_play_delete_requested = 0;
    }
}

static void mlv_play_osd_quality(char *msg, uint32_t msg_len, uint32_t selected)
{
    if(selected)
    {
        mlv_play_quality = MOD(mlv_play_quality + 1, 2);
    }
    
    if(msg)
    {
        snprintf(msg, msg_len, mlv_play_quality?"fast":"color");
    }
}

/* V10: one click of the dial back (-1) or forward (+1).  Paused: one
 * frame a click, so a frame can be picked exactly; turned quickly it speeds up to a second, then
 * five seconds a click.  Playing: two seconds a click (five when turned quickly), and it plays on
 * from there. */
static void mlv_play_scrub(int dir)
{
    static int last_ms = 0, last_dir = 0, streak = 0;
    int now = get_ms_clock();
    int recent = (dir == last_dir && now - last_ms < 300);
    streak = recent ? streak + 1 : 0;
    last_ms = now; last_dir = dir;

    int total = mlv_play_pos_total;
    if (total <= 0 || mlv_play_pos_frame < 0) return;          /* nothing on screen yet */
    int fps = mlv_play_pos_fps1000 ? (int)((mlv_play_pos_fps1000 + 500) / 1000) : 24;
    if (fps < 1) fps = 1;

    int step;
    if (mlv_play_paused) step = (streak < 6) ? 1 : (streak < 16) ? fps : 5 * fps;
    else                 step = (streak < 6) ? 2 * fps : 5 * fps;

    /* from the frame asked for last, while that jump may still be on its way */
    int base = (recent || mlv_play_seek_pending()) ? mlv_play_seek_target : mlv_play_pos_frame;
    mlv_play_seek_target = COERCE(base + dir * step, 0, total - 1);
    mlv_play_seek_req++;
}

static void mlv_play_osd_prev(char *msg, uint32_t msg_len, uint32_t selected)
{
    if(selected)
    {
        mlv_play_prev();
    }
    
    if(msg)
    {
        snprintf(msg, msg_len, "<<");
    }
}

static void mlv_play_osd_next(char *msg, uint32_t msg_len, uint32_t selected)
{
    if(selected)
    {
        mlv_play_next();
    }
    
    if(msg)
    {
        snprintf(msg, msg_len, ">>");
    }
}

static void mlv_play_osd_pause(char *msg, uint32_t msg_len, uint32_t selected)
{
    if(selected)
    {
        mlv_play_paused = MOD(mlv_play_paused + 1, 2);
    }
    
    if(msg)
    {
        snprintf(msg, msg_len, mlv_play_paused?"|>":"||");
    }
}

/* back to the gallery (V10; it used to leave the player: MENU or PLAY in the gallery do that now) */
static void mlv_play_osd_quit(char *msg, uint32_t msg_len, uint32_t selected)
{
    if(selected)
    {
        mlv_play_return_to_gallery = 1;
        mlv_play_paused = 0;
        mlv_play_stopfile = 1;
    }
    
    if(msg)
    {
        snprintf(msg, msg_len, "Back");
    }
}

static uint32_t mlv_play_osd_delete_selected = 0;

static void mlv_play_osd_delete(char *msg, uint32_t msg_len, uint32_t selected)
{
    uint32_t max_time = 5000;

    if(selected)
    {
        if(!mlv_play_osd_delete_selected || selected == 2)
        {
            mlv_play_osd_force_redraw = 1;
            mlv_play_osd_delete_selected = get_ms_clock();
        }
        else
        {
            mlv_play_osd_force_redraw = 0;
            mlv_play_osd_delete_selected = 0;
            mlv_play_delete_request();
        }
    }
    
    if(msg)
    {
        uint32_t time_passed = get_ms_clock() - mlv_play_osd_delete_selected;
        uint32_t seconds = (max_time - time_passed) / 1000;
        
        if(mlv_play_osd_delete_selected && seconds > 0)
        {
            snprintf(msg, msg_len, "[delete? %ds]", seconds);
        }
        else
        {
            mlv_play_osd_delete_selected = 0;
            mlv_play_osd_force_redraw = 0;
            snprintf(msg, msg_len, "Del");
        }
    }
}

static void(*mlv_play_osd_items[])(char *, uint32_t,  uint32_t) = { &mlv_play_osd_prev, &mlv_play_osd_pause, &mlv_play_osd_next, &mlv_play_osd_quality, &mlv_play_osd_delete, &mlv_play_osd_quit };

static uint32_t mlv_play_osd_handle(uint32_t msg)
{
    switch(msg)
    {
        case MODULE_KEY_PRESS_SET:
        case MODULE_KEY_JOY_CENTER:
        {
            /* execute menu item */
            mlv_play_osd_items[mlv_play_osd_item](NULL, 0, 1);
            break;
        }
        
        case MODULE_KEY_WHEEL_UP:
        //case MODULE_KEY_WHEEL_LEFT:
        case MODULE_KEY_PRESS_LEFT:
        {
            if(mlv_play_osd_item > 0)
            {
                mlv_play_osd_item--;
            }
            break;
        }
        
        case MODULE_KEY_WHEEL_DOWN:
        //case MODULE_KEY_WHEEL_RIGHT:
        case MODULE_KEY_PRESS_RIGHT:
        {
            if(mlv_play_osd_item < COUNT(mlv_play_osd_items) - 1)
            {
                mlv_play_osd_item++;
            }
            break;
        }
    }
    
    return 0;
}

/* V10: the timeline above the control bar - where the frame on screen is in the clip, with the
 * time so far on the left and the clip's length on the right.  Drawn with the bar; while the bar
 * is up, only what changed is painted over in place (no clearing: no flicker). */
static int tl_x = 0, tl_y = 0, tl_w = 0, tl_h = 0;     /* where it is, 0 = not drawn */
static int tl_last_px = -1, tl_last_sec = -1, tl_last_total = -1;

static void mlv_play_time_text(char *out, int len, int sec)
{
    if (sec >= 3600) snprintf(out, len, "%d:%02d:%02d", sec / 3600, sec / 60 % 60, sec % 60);
    else             snprintf(out, len, "%d:%02d", sec / 60, sec % 60);
}

static int mlv_play_frame_sec(int frame)
{
    uint32_t f1000 = mlv_play_pos_fps1000;
    if (!f1000) return 0;
    return (int)((uint64_t) frame * 1000 / f1000);
}

static void mlv_play_timeline_paint(int full)
{
    if (tl_w <= 0) return;
    int total = mlv_play_pos_total, frame = mlv_play_pos_frame;
    if (total <= 0 || frame < 0) return;
    int fh = font_med.height;

    char tot[16], cur[16], widest[16];
    int total_sec = mlv_play_frame_sec(total);
    int sec = mlv_play_frame_sec(frame);
    mlv_play_time_text(tot, sizeof(tot), total_sec);
    mlv_play_time_text(cur, sizeof(cur), sec);
    /* room for the widest time this clip can show: every digit as wide as an 8 */
    snprintf(widest, sizeof(widest), "%s", tot);
    for (char *c = widest; *c; c++) if (*c != ':') *c = '8';
    int tw = pb_text_width(widest);

    int pad = 18, gap = 14;
    int tx0 = tl_x + pad + tw + gap, tx1 = tl_x + tl_w - pad - tw - gap;
    if (tx1 - tx0 < 40) return;
    int cy = tl_y + tl_h / 2;
    int px = tx0 + (int)((int64_t)(tx1 - tx0) * frame / MAX(total - 1, 1));

    if (full || sec != tl_last_sec || total != tl_last_total)
    {
        if (!full)
            bmp_fill(PB_NAVY, tl_x + pad, tl_y + (tl_h - fh) / 2, tw + 2, fh);    /* the old time */
        pb_text(tl_x + pad + tw - pb_text_width(cur), tl_y + (tl_h - fh) / 2, cur, PB_TEXT, PB_NAVY);
        if (full || total != tl_last_total)
            pb_text(tl_x + tl_w - pad - tw, tl_y + (tl_h - fh) / 2, tot, PB_GREY, PB_NAVY);
        tl_last_sec = sec;
    }
    if (full || px != tl_last_px || total != tl_last_total)
    {
        /* the track: played part orange, the rest grey, a white mark for the frame on screen */
        int ph = fh - 4;
        bmp_fill(PB_NAVY, tx0 - 3, cy - ph / 2, tx1 - tx0 + 7, ph + 1);
        bmp_fill(PB_SEL,  tx0, cy - 2, px - tx0, 5);
        bmp_fill(PB_GREY, px, cy - 2, tx1 - px, 5);
        bmp_fill(PB_TEXT, px - 2, cy - ph / 2, 5, ph + 1);
        tl_last_px = px;
    }
    tl_last_total = total;
}

/* while the bar is up: paint over what moved */
static void mlv_play_timeline_update()
{
    if (mlv_play_osd_state == MLV_PLAY_MENU_SHOWN)
    {
        mlv_play_timeline_paint(0);
    }
}

static uint32_t mlv_play_osd_draw()
{
    uint32_t redraw = 0;
    uint32_t border = 4;
    uint32_t y_offset = 28;

    int fh = font_med.height;
    int bar_h = fh + 28;                /* rounded bar */
    int cap_h = bar_h - 14;             /* selection capsule */

    /* what was drawn last time, to undraw it */
    static int last_x = 0, last_y = 0, last_w = 0, last_h = 0;

    if (last_w > 0)
    {
        bmp_fill(COLOR_EMPTY, last_x, last_y, last_w, last_h);
        last_w = 0;
    }

    /* handle animation */
    switch(mlv_play_osd_state)
    {
        case MLV_PLAY_MENU_SHOWN:
        {
            redraw = 0;
            break;
        }
        
        case MLV_PLAY_MENU_HIDDEN:
        case MLV_PLAY_MENU_IDLE:
        {
            mlv_play_osd_y = os.y_max + 1;
            redraw = 0;
            break;
        }
        
        case MLV_PLAY_MENU_FADEIN:
        {
            int y_top = os.y_max - bar_h - y_offset;
            mlv_play_osd_y = MAX(mlv_play_osd_y - border, y_top);
            if(mlv_play_osd_y <= y_top)
            {
                mlv_play_osd_state = MLV_PLAY_MENU_SHOWN;
            }
            redraw = 1;
            break;
        }
        
        case MLV_PLAY_MENU_FADEOUT:
        {
            int y_bottom = os.y_max + 1;
            mlv_play_osd_y = MIN(mlv_play_osd_y + border, y_bottom);
            if(mlv_play_osd_y >= y_bottom)
            {
                mlv_play_osd_state = MLV_PLAY_MENU_HIDDEN;
            }
            redraw = 1;
            break;
        }
    }

    /* nothing to draw while the bar is below the screen */
    if (mlv_play_osd_y >= os.y_max)
    {
        return redraw;
    }

    /* what to draw: a transport icon or a word for every button */
    char label[COUNT(mlv_play_osd_items)][24];
    int kind[COUNT(mlv_play_osd_items)];
    int width[COUNT(mlv_play_osd_items)];
    int gap = 6;
    int pad = 20;
    int icon_w = 58;
    int total = 16 + gap * (COUNT(mlv_play_osd_items) - 1);

    for(uint32_t pos = 0; pos < COUNT(mlv_play_osd_items); pos++)
    {
        char msg[64];
        mlv_play_osd_items[pos](msg, sizeof(msg), 0);
        kind[pos] = pb_button_label(msg, label[pos], sizeof(label[pos]));
        width[pos] = (kind[pos] == PB_TEXT_BUTTON) ? pb_text_width(label[pos]) + 2 * pad : icon_w;
        total += width[pos];
    }

    int x = mlv_play_osd_x - total / 2;
    int y = mlv_play_osd_y;

    pb_round_rect(x, y, total, bar_h, bar_h / 2, PB_NAVY);
    last_x = x; last_y = y; last_w = total; last_h = bar_h;
    tl_w = 0;

    /* V10: the timeline, once the bar is fully up */
    if (y + bar_h <= os.y_max && mlv_play_pos_total > 0 && mlv_play_pos_frame >= 0)
    {
        tl_h = fh + 14;
        tl_x = x; tl_w = total; tl_y = y - tl_h - 8;
        pb_round_rect(tl_x, tl_y, tl_w, tl_h, tl_h / 2, PB_NAVY);
        mlv_play_timeline_paint(1);
        last_y = tl_y; last_h = y + bar_h - tl_y;
    }

    /* the content is drawn only once the bar is fully on screen */
    if (y + bar_h <= os.y_max)
    {
        int cx = x + 8;

        for(uint32_t pos = 0; pos < COUNT(mlv_play_osd_items); pos++)
        {
            int selected = (pos == mlv_play_osd_item);
            int bg = selected ? PB_SEL : PB_NAVY;
            int fg = selected ? PB_SEL_TEXT : PB_TEXT;

            if (selected)
            {
                pb_round_rect(cx, y + 7, width[pos], cap_h, cap_h / 2, PB_SEL);
            }

            if (kind[pos] == PB_TEXT_BUTTON)
            {
                pb_text(cx + pad, y + (bar_h - fh) / 2, label[pos], fg, bg);
            }
            else
            {
                pb_icon(kind[pos], cx + width[pos] / 2, y + bar_h / 2, 10, fg);
            }

            cx += width[pos] + gap;
        }
    }

    return redraw;
}

static void mlv_play_osd_act(void *handler)
{
    int entry = 0;
    
    for(entry = 0; entry < COUNT(mlv_play_osd_items); entry++)
    {
        if(mlv_play_osd_items[entry] == handler)
        {
            mlv_play_osd_item = entry;
            mlv_play_osd_state = MLV_PLAY_MENU_FADEIN;
            return;
        }
    }
}

static void mlv_play_osd_task(void *priv)
{
    mlv_play_osd_running = 1;
    uint32_t next_render_time = get_ms_clock() + mlv_play_render_timestep;
 
    mlv_play_osd_state = MLV_PLAY_MENU_IDLE;
    mlv_play_osd_item = 1;
    mlv_play_paused = 0;
    mlv_play_exact_fps = 1;     /* V10: always real time (frame by frame: pause and turn the dial) */   
    
    uint32_t last_keypress_time = get_ms_clock();
    TASK_LOOP
    {
        uint32_t key;
        uint32_t timeout = next_render_time - get_ms_clock();
        
        timeout = MIN(timeout, mlv_play_idle_timestep);
        /* V10: the timeline follows the picture while the bar is up */
        if (mlv_play_osd_state == MLV_PLAY_MENU_SHOWN) timeout = MIN(timeout, 50);
        int timeline_only = 0;

        /* gallery on screen: it reads the keys itself; draw nothing */
        if (mlv_play_in_gallery)
        {
            mlv_play_gal_osd_ack = 1;
            if (mlv_play_render_abort)
            {
                break;
            }
            msleep(20);
            continue;
        }
        mlv_play_gal_osd_ack = 0;
        
        if(msg_queue_receive(mlv_play_queue_osd, &key, timeout))
        {
            /* no key: between full redraws, only the timeline */
            if ((int)(next_render_time - get_ms_clock()) > 0 && mlv_play_osd_state == MLV_PLAY_MENU_SHOWN)
            {
                timeline_only = 1;
            }
        }
        else
        {
            if (mlv_play_in_gallery)
            {
                /* the gallery opened while we waited: the key is its own */
                if (key)
                {
                    msg_queue_post(mlv_play_queue_osd, key);
                }
                continue;
            }

            /* there was a keypress */
            last_keypress_time = get_ms_clock();
            
            /* no matter which state - these are handled */
            switch(key)
            {
                /* MENU goes back to the gallery (as Back on the control bar) */
                case MODULE_KEY_MENU:
                    mlv_play_return_to_gallery = 1;
                    mlv_play_paused = 0;
                    mlv_play_stopfile = 1;
                    break;

                /* V10: the dial scrubs through the clip (other clips: in the gallery); with the bar
                 * up, only the timeline is repainted */
                case MODULE_KEY_WHEEL_LEFT:
                    mlv_play_scrub(-1);
                    timeline_only = (mlv_play_osd_state == MLV_PLAY_MENU_SHOWN);
                    if(mlv_play_osd_state != MLV_PLAY_MENU_SHOWN)
                    {
                        mlv_play_osd_state = MLV_PLAY_MENU_FADEIN;
                    }
                    break;
                    
                case MODULE_KEY_WHEEL_RIGHT:
                    mlv_play_scrub(1);
                    timeline_only = (mlv_play_osd_state == MLV_PLAY_MENU_SHOWN);
                    if(mlv_play_osd_state != MLV_PLAY_MENU_SHOWN)
                    {
                        mlv_play_osd_state = MLV_PLAY_MENU_FADEIN;
                    }
                    break;
                    
                case MODULE_KEY_TRASH:
                    mlv_play_osd_act(&mlv_play_osd_delete);
                    mlv_play_osd_delete(NULL, 0, 2);
                    break;

                case MODULE_KEY_PLAY:
                    mlv_play_osd_act(&mlv_play_osd_pause);
                    mlv_play_osd_pause(NULL, 0, 1);
                    break;

                case MODULE_KEY_PRESS_ZOOMIN:
                    mlv_play_osd_state = MLV_PLAY_MENU_HIDDEN;
                    mlv_play_zoom = (mlv_play_zoom + 1) % 4;
                    raw_twk_set_zoom(mlv_play_zoom, mlv_play_zoom_x_pct, mlv_play_zoom_y_pct);
                    break;
                    
                case MODULE_KEY_PRESS_UP:
                    mlv_play_zoom_y_pct = MAX(0, mlv_play_zoom_y_pct - 10);
                    raw_twk_set_zoom(mlv_play_zoom, mlv_play_zoom_x_pct, mlv_play_zoom_y_pct);
                    break;

                case MODULE_KEY_PRESS_DOWN:
                    mlv_play_zoom_y_pct = MIN(100, mlv_play_zoom_y_pct + 10);
                    raw_twk_set_zoom(mlv_play_zoom, mlv_play_zoom_x_pct, mlv_play_zoom_y_pct);
                    break;

                case MODULE_KEY_PRESS_LEFT:
                    mlv_play_zoom_x_pct = MAX(0, mlv_play_zoom_x_pct - 10);
                    raw_twk_set_zoom(mlv_play_zoom, mlv_play_zoom_x_pct, mlv_play_zoom_y_pct);
                    break;

                case MODULE_KEY_PRESS_RIGHT:
                    mlv_play_zoom_x_pct = MIN(100, mlv_play_zoom_x_pct + 10);
                    raw_twk_set_zoom(mlv_play_zoom, mlv_play_zoom_x_pct, mlv_play_zoom_y_pct);
                    break;
            }
            
            switch(mlv_play_osd_state)
            {
                case MLV_PLAY_MENU_SHOWN:
                case MLV_PLAY_MENU_FADEIN:
                {
                    if(key == MODULE_KEY_Q || key == MODULE_KEY_PICSTYLE)
                    {
                        if (!mlv_play_osd_force_redraw)
                        {
                            mlv_play_osd_state = MLV_PLAY_MENU_FADEOUT;
                        }
                    }
                    else
                    {
                        mlv_play_osd_handle(key);
                    }
                    break;
                }

                /* when fading out, still handle and fade back in */
                case MLV_PLAY_MENU_FADEOUT:
                {
                    if(!mlv_play_zoom)
                    {
                        mlv_play_osd_state = MLV_PLAY_MENU_FADEIN;
                        mlv_play_osd_handle(key);
                    }
                    break;
                }
                
                case MLV_PLAY_MENU_IDLE:
                case MLV_PLAY_MENU_HIDDEN:
                {
                    if(!mlv_play_zoom)
                    {
                        if (key == MODULE_KEY_PRESS_SET || key == MODULE_KEY_Q || key == MODULE_KEY_PICSTYLE)
                        {
                            mlv_play_osd_state = MLV_PLAY_MENU_FADEIN;
                        }
                        if (key == MODULE_KEY_INFO)
                        {
                            clrscr();
                            mlv_play_info = MOD(mlv_play_info + 1, 2) ? 2 : 0;
                        }
                    }
                    break;
                }
            }
        }
        uint32_t idle_time = get_ms_clock() - last_keypress_time;
        
        if(mlv_play_render_abort)
        {
            break;
        }

        if (timeline_only)
        {
            mlv_play_timeline_update();
            continue;
        }
        
        if(mlv_play_osd_draw())
        {
            next_render_time = get_ms_clock() + mlv_play_render_timestep;
        }
        else
        {
            next_render_time = get_ms_clock() + mlv_play_idle_timestep;
            
            /* when redrawing is forced, keep OSD shown */
            if(mlv_play_osd_force_redraw)
            {
                mlv_play_osd_state = MLV_PLAY_MENU_SHOWN;
            }
            else if(idle_time > mlv_play_osd_idle && mlv_play_osd_state == MLV_PLAY_MENU_SHOWN)
            {
                mlv_play_osd_state = MLV_PLAY_MENU_FADEOUT;
            }
        }
        continue;
    }
    mlv_play_osd_running = 0;
}


static void mlv_play_xref_resize(frame_xref_t **table, uint32_t entries, uint32_t *allocated)
{
    /* make sure there is no crappy pointer before using */
    if(*allocated == 0)
    {
        *table = NULL;
    }
    
    /* only resize if the buffer is too small */
    if(entries * sizeof(frame_xref_t) > *allocated)
    {
        *allocated += (entries + 1) * sizeof(frame_xref_t);
        *table = realloc(*table, *allocated);
    }
}

static void mlv_play_xref_sort(frame_xref_t *table, uint32_t entries)
{
    if (!entries) return;
    
    uint32_t n = entries;
    do
    {
        uint32_t newn = 1;
        for (uint32_t i = 0; i < n-1; ++i)
        {
            if (table[i].frameTime > table[i+1].frameTime)
            {
                frame_xref_t tmp = table[i+1];
                table[i+1] = table[i];
                table[i] = tmp;
                newn = i + 1;
            }
        }
        n = newn;
    } while (n > 1);
}

static mlv_xref_hdr_t *mlv_play_load_index(char *base_filename)
{
    mlv_xref_hdr_t *block_hdr = NULL;
    char filename[128];
    FILE *in_file = NULL;

    strncpy(filename, base_filename, sizeof(filename));
    strcpy(&filename[strlen(filename) - 3], "IDX");
    
    in_file = FIO_OpenFile(filename, O_RDONLY | O_SYNC);
    
    if (!in_file)
    {
        return NULL;
    }
    
    TASK_LOOP
    {
        mlv_hdr_t buf;
        int64_t position = 0;
        
        position = FIO_SeekSkipFile(in_file, 0, SEEK_CUR);
        
        if(FIO_ReadFile(in_file, &buf, sizeof(mlv_hdr_t)) != sizeof(mlv_hdr_t))
        {
            break;
        }
        
        /* jump back to the beginning of the block just read */
        FIO_SeekSkipFile(in_file, position, SEEK_SET);

        /* we should check the MLVI header for matching UID value to make sure its the right index... */
        if(!memcmp(buf.blockType, "XREF", 4))
        {
            block_hdr = fio_malloc(buf.blockSize);

            if(FIO_ReadFile(in_file, block_hdr, buf.blockSize) != (int32_t)buf.blockSize)
            {
                free(block_hdr);
                block_hdr = NULL;
            }
        }
        else
        {
            FIO_SeekSkipFile(in_file, position + buf.blockSize, SEEK_SET);
        }
        
        /* we are at the same position as before, so abort */
        if(position == FIO_SeekSkipFile(in_file, 0, SEEK_CUR))
        {
            break;
        }
    }
    
    FIO_CloseFile(in_file);
    
    return block_hdr;
}

static void mlv_play_save_index(char *base_filename, mlv_file_hdr_t *ref_file_hdr, int fileCount, frame_xref_t *index, int entries)
{
    char filename[128];
    FILE *out_file = NULL;

    strncpy(filename, base_filename, sizeof(filename));
    strcpy(&filename[strlen(filename) - 3], "IDX");
    
    out_file = FIO_CreateFile(filename);
    
    if (!out_file)
    {
        return;
    }
    
    /* first write MLVI header */
    mlv_file_hdr_t file_hdr = *ref_file_hdr;
    
    /* update fields */
    file_hdr.blockSize = sizeof(mlv_file_hdr_t);
    file_hdr.videoFrameCount = 0;
    file_hdr.audioFrameCount = 0;
    file_hdr.fileNum = fileCount + 1;
    
    FIO_WriteFile(out_file, &file_hdr, sizeof(mlv_file_hdr_t));

    /* now write XREF block */
    mlv_xref_hdr_t hdr;
    
    memset(&hdr, 0x00, sizeof(mlv_xref_hdr_t));
    memcpy(hdr.blockType, "XREF", 4);
    hdr.blockSize = sizeof(mlv_xref_hdr_t) + entries * sizeof(mlv_xref_t);
    hdr.entryCount = entries;
    
    if(FIO_WriteFile(out_file, &hdr, sizeof(mlv_xref_hdr_t)) != sizeof(mlv_xref_hdr_t))
    {
        FIO_CloseFile(out_file);
        return;
    }
    
    uint32_t last_pct = 0;
    mlv_play_progressbar(0, "");
    
    /* allocate at least 512 byte */
    uint32_t entry_count = (512 / sizeof(mlv_xref_t)) + 1;
    mlv_xref_t *buffer = malloc(sizeof(mlv_xref_t) * entry_count);
    
    if(!buffer)
    {
        FIO_CloseFile(out_file);
        return;
    }
    
    /* and then the single entries */
    for(int entry = 0; entry < entries; entry++)
    {
        uint32_t buffer_pos = entry % entry_count;
        mlv_xref_t *field = &buffer[buffer_pos];
        uint32_t pct = (entry * 100) / entries;
        
        if(last_pct != pct)
        {
            char msg[36];
            
            snprintf(msg, sizeof(msg), "Saving index (%d entries)...", entries);
            mlv_play_progressbar(pct, msg);
            last_pct = pct;
        }
        memset(field, 0x00, sizeof(mlv_xref_t));
        
        field->frameOffset = index[entry].frameOffset;
        field->fileNumber = index[entry].fileNumber;
        field->frameType = index[entry].frameType;
        
        if((buffer_pos + 1) == entry_count || ((entry + 1) == entries))
        {
            int32_t write_size = (buffer_pos + 1) * sizeof(mlv_xref_t);
            
            if(FIO_WriteFile(out_file, buffer, write_size) != write_size)
            {
                free(buffer);
                FIO_CloseFile(out_file);
                return;
            }
        }
    }
    
    free(buffer);
    FIO_CloseFile(out_file);
}

static void mlv_play_build_index(char *filename, FILE **chunk_files, uint32_t chunk_count)
{
    frame_xref_t *frame_xref_table = NULL;
    uint32_t frame_xref_entries = 0;
    uint32_t frame_xref_allocated = 0;
    mlv_file_hdr_t main_header;
    
    for(uint32_t chunk = 0; chunk < chunk_count; chunk++)
    {
        uint32_t last_pct = 0;
        int64_t size = 0;
        int64_t position = 0;
        
        size = FIO_SeekSkipFile(chunk_files[chunk], 0, SEEK_END);
        FIO_SeekSkipFile(chunk_files[chunk], 0, SEEK_SET);
        
        mlv_play_progressbar(0, "");
        
        while(1)
        {
            if(ml_shutdown_requested)
            {
                break;
            }
            
            mlv_hdr_t buf;
            uint64_t timestamp = 0;
            
            uint32_t pct = ((position / 10) / (size / 1000));
            
            if(last_pct != pct)
            {
                char msg[100];
                
                snprintf(msg, sizeof(msg), "Building index... (%d/%d)", chunk + 1, chunk_count);
                mlv_play_progressbar(pct, msg);
                last_pct = pct;
            }
            
            int read = FIO_ReadFile(chunk_files[chunk], &buf, sizeof(mlv_hdr_t));
            
            if(read != sizeof(mlv_hdr_t))
            {
                if(read <= 0)
                {
                    break;
                }
                else
                {
                    bmp_printf(FONT_MED, 30, 190, "File #%d ends prematurely, %d bytes read", chunk, read);
                    beep();
                    msleep(2000);
                    return;
                }
            }
            
            /* unexpected block header size? */
            if(buf.blockSize < sizeof(mlv_hdr_t) || buf.blockSize > 50 * 1024 * 1024)
            {
                bmp_printf(FONT_MED, 30, 190, "Invalid header size: %d bytes at 0x%08X", buf.blockSize, position);
                beep();
                msleep(2000);
                return;
            }

            /* file header */
            if(!memcmp(buf.blockType, "MLVI", 4))
            {
                mlv_file_hdr_t file_hdr;
                uint32_t hdr_size = MIN(sizeof(mlv_file_hdr_t), buf.blockSize);
                
                FIO_SeekSkipFile(chunk_files[chunk], position, SEEK_SET);
                
                /* read the whole header block, but limit size to either our local type size or the written block size */
                if(FIO_ReadFile(chunk_files[chunk], &file_hdr, hdr_size) != (int32_t)hdr_size)
                {
                    bmp_printf(FONT_MED, 30, 190, "File ends prematurely during MLVI");
                    beep();
                    msleep(2000);
                    return;
                }

                /* is this the first file? */
                if(file_hdr.fileNum == 0)
                {
                    memcpy(&main_header, &file_hdr, sizeof(mlv_file_hdr_t));
                }
                else
                {
                    /* no, its another chunk */
                    if(main_header.fileGuid != file_hdr.fileGuid)
                    {
                        bmp_printf(FONT_MED, 30, 190, "Error: GUID within the file chunks mismatch!");
                        beep();
                        msleep(2000);
                        return;
                    }
                }
                
                /* emulate timestamp zero (will overwrite version string) */
                timestamp = 0;
            }
            else
            {
                /* all other blocks have a timestamp */
                timestamp = buf.timestamp;
            }
            
            /* dont index NULL blocks */
            if(memcmp(buf.blockType, "NULL", 4))
            {
                mlv_play_xref_resize(&frame_xref_table, frame_xref_entries + 1, &frame_xref_allocated);
                
                /* add xref data */
                frame_xref_table[frame_xref_entries].frameTime = timestamp;
                frame_xref_table[frame_xref_entries].frameOffset = position;
                frame_xref_table[frame_xref_entries].fileNumber = chunk;
                frame_xref_table[frame_xref_entries].frameType =
                    !memcmp(buf.blockType, "VIDF", 4) ? MLV_FRAME_VIDF :
                    !memcmp(buf.blockType, "AUDF", 4) ? MLV_FRAME_AUDF :
                    MLV_FRAME_UNSPECIFIED;
                
                frame_xref_entries++;
            }
            
            position += buf.blockSize;
            FIO_SeekSkipFile(chunk_files[chunk], position, SEEK_SET);
        }
    }
    
    mlv_play_xref_sort(frame_xref_table, frame_xref_entries);
    mlv_play_save_index(filename, &main_header, chunk_count, frame_xref_table, frame_xref_entries);
}

static mlv_xref_hdr_t *mlv_play_get_index(char *filename, FILE **chunk_files, uint32_t chunk_count)
{
    mlv_xref_hdr_t *table = NULL;
    
    table = mlv_play_load_index(filename);
    if(table)
    {
        return table;
    }
    
    bmp_printf(FONT_LARGE, 30, 100, "Preparing:", filename);
    bmp_printf(FONT_MED, 40, 100 + font_large.height + 1, filename);
    mlv_play_build_index(filename, chunk_files, chunk_count);
    
    return mlv_play_load_index(filename);
}

static unsigned int mlv_play_is_raw(FILE *f)
{
    lv_rec_file_footer_t footer;

    /* get current position in file, seek to footer, read and go back where we were */
    int64_t old_pos = FIO_SeekSkipFile(f, 0, SEEK_CUR);
    FIO_SeekSkipFile(f, -(int64_t)sizeof(lv_rec_file_footer_t), SEEK_END);
    int read = FIO_ReadFile(f, &footer, sizeof(lv_rec_file_footer_t));
    FIO_SeekSkipFile(f, old_pos, SEEK_SET);

    /* check if the footer was read */
    if(read != sizeof(lv_rec_file_footer_t))
    {
        return 0;
    }
    
    /* check if the footer is in the right format */
    if(strncmp((char *)footer.magic, "RAWM", 4))
    {
        return 0;
    }
    
    return 1;
}

static unsigned int mlv_play_is_mlv(FILE *f)
{
    mlv_file_hdr_t header;

    /* get current position in file, seek to footer, read and go back where we were */
    int64_t old_pos = FIO_SeekSkipFile(f, 0, SEEK_CUR);
    FIO_SeekSkipFile(f, 0, SEEK_SET);
    int read = FIO_ReadFile(f, &header, sizeof(mlv_file_hdr_t));
    FIO_SeekSkipFile(f, old_pos, SEEK_SET);

    /* check if the footer was read */
    if(read != sizeof(mlv_file_hdr_t))
    {
        return 0;
    }
    
    /* check if the footer is in the right format */
    if(strncmp((char *)header.fileMagic, "MLVI", 4))
    {
        return 0;
    }
    
    return 1;
}

static unsigned int mlv_play_read_footer(FILE *f)
{
    lv_rec_file_footer_t footer;

    /* get current position in file, seek to footer, read and go back where we were */
    int64_t old_pos = FIO_SeekSkipFile(f, 0, SEEK_CUR);
    FIO_SeekSkipFile(f, - (int64_t)sizeof(lv_rec_file_footer_t), SEEK_END);
    int read = FIO_ReadFile(f, &footer, sizeof(lv_rec_file_footer_t));
    FIO_SeekSkipFile(f, old_pos, SEEK_SET);

    /* check if the footer was read */
    if(read != sizeof(lv_rec_file_footer_t))
    {
        bmp_printf(FONT_MED, 30, 190, "File position mismatch. Read %d", read);
        beep();
        msleep(1000);
    }
    
    /* check if the footer is in the right format */
    if(strncmp((char *)footer.magic, "RAWM", 4))
    {
        bmp_printf(FONT_MED, 30, 190, "Footer format mismatch");
        beep();
        msleep(1000);
        return 0;
    }
        
    /* update global variables with data from footer */
    res_x = footer.xRes;
    res_y = footer.yRes;
    frame_count = footer.frameCount + 1;
    frame_size = footer.frameSize;
    raw_info.white_level = footer.raw_info.white_level;
    raw_info.black_level = footer.raw_info.black_level;
    fps1000 = footer.sourceFpsx1000;
    
    return 1;
}


static FILE **mlv_play_load_chunks(char *base_filename, uint32_t *entries)
{
    uint32_t seq_number = 0;
    char filename[128];
    
    *entries = 0;
    
    strncpy(filename, base_filename, sizeof(filename));
    FILE **files = malloc(sizeof(FILE*));
    
    files[0] = FIO_OpenFile(filename, O_RDONLY | O_SYNC);
    if (!files[0])
    {
        return NULL;
    }
    
    (*entries)++;
    while(seq_number < 99)
    {
        files = realloc(files, (*entries + 1) * sizeof(FILE*));
        
        /* check for the next file M00, M01 etc */
        char seq_name[3];

        snprintf(seq_name, 3, "%02d", seq_number);
        seq_number++;

        strcpy(&filename[strlen(filename) - 2], seq_name);

        /* try to open from A: first*/
        filename[0] = 'A';
        files[*entries] = FIO_OpenFile(filename, O_RDONLY | O_SYNC);
        
        /* if failed, try B */
        if (!files[*entries])
        {
            filename[0] = 'B';
            files[*entries] = FIO_OpenFile(filename, O_RDONLY | O_SYNC);
        }
        
        /* when succeeded, check for next chunk, else abort */
        if (files[*entries])
        {
            (*entries)++;
        }
        else
        {
            break;
        }
    }
    return files;
}

static void mlv_play_close_chunks(FILE **chunk_files, uint32_t chunk_count)
{
    if(!chunk_files || !chunk_count || chunk_count > 100)
    {
        bmp_printf(FONT_MED, 30, 400, "mlv_play_close_chunks(): faulty parameters");
        beep();
        return;
    }
    
    for(uint32_t pos = 0; pos < chunk_count; pos++)
    {
        FIO_CloseFile(chunk_files[pos]);
    }
}

/* just don't run it on overexposed footage :) */
static void check_dup_frame(frame_buf_t *buffer)
{
    /* extremely unlikely to get identical values
     * in subsequent frames, because of the noise
     * exception: overexposed areas
     * checking a small number of pixels should be
     * enough for non-overexposed footage, and very fast */

    struct sample
    {
        int pixels[5][5];
    } __attribute__((packed));

    /* store a small sample from current frame and also last 3 frames */
    static struct sample prev_samples[4] = {
        { { { -1 } } },
        { { { -2 } } },
        { { { -3 } } },
        { { { -4 } } },
    };

    prev_samples[3] = prev_samples[2];
    prev_samples[2] = prev_samples[1];
    prev_samples[1] = prev_samples[0];

    /* sample the current frame (all channels) */
    for (int i = -2; i <= 2; i++)
    {
        for (int j = -2; j <= 2; j++)
        {
            prev_samples[0].pixels[i+2][j+2] = 
                raw_get_pixel_ex(
                    buffer->frameBufferAligned,
                    buffer->xRes / 2 + j * 49,
                    buffer->yRes / 2 + i * 49
                );
        }
    }

    /* compare current frame with past samples */
    for (int i = 1; i <= 3; i++)
    {
        if (memcmp(&prev_samples[0], &prev_samples[i], sizeof(prev_samples[0])) == 0)
        {
            printf("Duplicate frame (%d)\n", i);
        }
    }
}

static int binning_skipping_y = 0;
static int binning_skipping_x = 0;

static void mlv_play_render_frame(frame_buf_t *buffer)
{
    mlv_play_pos_frame = buffer->frameIndex;
    raw_info.buffer = buffer->frameBufferAligned;
    raw_info.bits_per_pixel = buffer->bitDepth;
    raw_info.black_level = buffer->blackLevel;
    raw_info.white_level = buffer->whiteLevel;
    raw_set_geometry(buffer->xRes, buffer->yRes, 0, 0, 0, 0);

    binning_skipping_y = buffer->yBinSkip;
    binning_skipping_x = buffer->xBinSkip;

    raw_force_aspect_ratio(binning_skipping_x, binning_skipping_y);
    
    if(raw_twk_available())
    {
        raw_twk_render_ex(buffer->frameBufferAligned, buffer->xRes, buffer->yRes, buffer->bitDepth, mlv_play_quality, buffer->blackLevel);
    }
    else
    {
        raw_preview_fast_ex((void*)-1,(void*)-1,-1,-1,mlv_play_quality);

        if (!mlv_play_paused)
        {
            check_dup_frame(buffer);
        }
    }
}

/* Has something been drawn over the picture?  Canon's own playback screen ("No image": the card holds
 * no photos) sits under the player and can redraw itself at any time; it stayed on top of a long clip
 * until the gallery was opened (V10 test 2026-12-27).  Between the info card and the timeline the player
 * draws nothing while a clip runs, so nothing must be there: a coarse grid, and a fine one in the middle,
 * where Canon's text is. */
static int mlv_play_overlay_covered(void)
{
    int hits = 0;
    for (int y = 120; y <= 320; y += 20)
        for (int x = 40; x <= 680; x += 40)
            if (bmp_getpixel(x, y) != COLOR_EMPTY) hits++;
    for (int y = 212; y <= 268; y += 4)
        for (int x = 260; x <= 460; x += 5)
            if (bmp_getpixel(x, y) != COLOR_EMPTY) hits++;
    return hits > 4;
}

/* called with every picture shown; looks 4 times a second */
static void mlv_play_uncover(void)
{
    static int last = 0;
    int now = get_ms_clock();
    if (now - last < 250 && now >= last) return;
    last = now;
    if (mlv_play_in_gallery || mlv_play_should_stop()) return;
    if (!mlv_play_overlay_covered()) return;

    BMP_LOCK( clrscr(); )
    mlv_play_info = mlv_play_info ? 2 : 0;                      /* the info card again */
    msg_queue_post(mlv_play_queue_osd, (uint32_t) 0);           /* and the control bar, if it is up */
}

static void mlv_play_render_task(uint32_t priv)
{
    uint32_t redraw_loop = 0;
    
    frame_buf_t *buffer_paused = NULL;
    uint32_t seen_gen = mlv_play_seek_gen;
    
    TASK_LOOP
    {
        frame_buf_t *buffer;

        /* V10: a jump: the frame held while paused is from the old place - let it go, the next
         * one to arrive is the frame jumped to */
        if (seen_gen != mlv_play_seek_gen)
        {
            seen_gen = mlv_play_seek_gen;
            if (buffer_paused)
            {
                msg_queue_post(mlv_play_queue_empty, (uint32_t) buffer_paused);
                buffer_paused = NULL;
            }
        }
        
        /* signal to stop rendering */
        if(mlv_play_render_abort)
        {
            break;
        }
        
        /* user exited from playback */
        if(gui_state != GUISTATE_PLAYMENU)
        {
            break;
        }

        /* gallery on screen: give back the paused frame, draw nothing */
        if (mlv_play_in_gallery)
        {
            if (buffer_paused)
            {
                msg_queue_post(mlv_play_queue_empty, (uint32_t) buffer_paused);
                buffer_paused = NULL;
            }
            mlv_play_gal_render_ack = 1;
            msleep(20);
            continue;
        }
        mlv_play_gal_render_ack = 0;
        
        if(mlv_play_paused && !mlv_play_should_stop() && buffer_paused)
        {
            mlv_play_render_frame(buffer_paused);
            mlv_play_uncover();
            /* V10: the info stays complete while paused (also after INFO switched it back on) */
            if (mlv_play_info && mlv_play_info_card_missing())
            {
                mlv_play_draw_info_full(&buffer_paused->messages);
            }
            msleep(100);
            continue;
        }
        
        /* is there something to render? */
        if(msg_queue_receive(mlv_play_queue_render, &buffer, 50))
        {
            continue;
        }

        /* the gallery opened while we waited: hand the frame back unshown */
        if (mlv_play_in_gallery)
        {
            msg_queue_post(mlv_play_queue_empty, (uint32_t) buffer);
            continue;
        }
        
        /* if in pause mode, fetch a buffer for pause display and keep it */
        if(mlv_play_paused)
        {
            if (buffer_paused && buffer_paused != buffer)
            {
                msg_queue_post(mlv_play_queue_empty, (uint32_t) buffer_paused);   /* V10: was lost */
            }
            buffer_paused = buffer;
            /* V10: shown at once (a scrubbed-to frame), with its frame number */
            mlv_play_render_frame(buffer_paused);
            mlv_play_uncover();
            if (mlv_play_info)
            {
                /* with its background if that is not there: at the end of a clip only the text
                 * was drawn, each word on its own little box (V10 test) */
                if (mlv_play_info == 2 || mlv_play_info_card_missing())
                {
                    mlv_play_info = 1;
                    mlv_play_draw_info_full(&buffer_paused->messages);
                }
                else
                {
                    mlv_play_draw_info(&buffer_paused->messages, 0);
                }
            }
            continue;
        }
        else if(buffer_paused)
        {
            /* free the pause display buffer */
            msg_queue_post(mlv_play_queue_empty, (uint32_t) buffer_paused);
            buffer_paused = NULL;
        }

        if(!buffer->frameBuffer)
        {
            bmp_printf(FONT_MED, 30, 400, "buffer empty");
            beep();
            msleep(1000);
            msg_queue_post(mlv_play_queue_empty, (uint32_t) buffer);
            break;
        }

        mlv_play_render_frame(buffer);
        mlv_play_uncover();
        
        /* if info display is requested, paint it. todo: thats OSD stuff, so it should be removed from here */
        if(mlv_play_info)
        {
            /* a simple way of forcing a redraw */
            if(mlv_play_info == 2)
            {
                redraw_loop = 0;
                mlv_play_info = 1;
            }
            
            /* cheap redraw every time, sometimes do a more expensive clearing too */
            if((redraw_loop % 10) && !mlv_play_info_card_missing())
            {
                mlv_play_draw_info(&buffer->messages, 0);
            }
            else
            {
                mlv_play_draw_info_full(&buffer->messages);
            }
            redraw_loop++;
        }
        else
        {
            redraw_loop = 0;
        }
        
        /* finished displaying, requeue frame buffer for refilling */
        msg_queue_post(mlv_play_queue_empty, (uint32_t) buffer);
    }
    
    if(buffer_paused)
    {
        msg_queue_post(mlv_play_queue_empty, (uint32_t) buffer_paused);
    }
    
    mlv_play_rendering = 0;
}

static uint32_t mlv_play_should_stop()
{
    /* powering off the camera is for sure a good reason to stop any playback (the sensor cleaning
     * runs first, before ML's own shutdown flag is set: stop then too, closing the clip) */
    if(ml_shutdown_requested || sensor_cleaning)
    {
        return 1;
    }
    
    /* not playing anymore because user left the current GUI state somehow */
    if(gui_state != GUISTATE_PLAYMENU)
    {
        return 1;
    }
    
    /* suddenly the render task exited, it makes no more sense to play */
    if(!mlv_play_rendering)
    {
        return 1;
    }
    
    /* the current file playback is requested to be stopped. reason might be a file change */
    if(mlv_play_stopfile)
    {
        return 1;
    }
    
    /* should the current file be deleted? stop playback first */
    if (mlv_play_delete_requested)
    {
        return 1;
    }
    
    return 0;
}

static void mlv_play_clear_screen()
{
    /* clear anything */
    vram_clear_lv();
    clrscr();
    
    /* update OSD */
    msg_queue_post(mlv_play_queue_osd, (uint32_t) 0);
    
    /* force redraw of info lines */
    mlv_play_info = mlv_play_info ? 2 : 0;
}

static void mlv_play_fps_tick(int expiry_value, void *priv)
{
    uint32_t offset = mlv_play_frame_dividers[mlv_play_frame_div_pos];
    mlv_play_frame_div_pos = (mlv_play_frame_div_pos + 1) % 3;

    if(mlv_play_timer_stop)
    {
        mlv_play_timer_stop = 0;
        return;
    }

    //if (!mlv_play_paused)
    {
        msg_queue_post(mlv_play_queue_fps, 0);
    }

    SetHPTimerNextTick(expiry_value, offset, &mlv_play_fps_tick, &mlv_play_fps_tick, NULL);
}

static void mlv_play_stop_fps_timer()
{
    mlv_play_timer_stop = 1;
    while(mlv_play_timer_stop)
    {
        msleep(20);
    }
}

static void mlv_play_start_fps_timer(uint32_t fps_nom, uint32_t fps_denom)
{
    if (fps_nom == 0 || fps_nom < 2 * fps_denom)
    {
        /* fps too low or bad metadata? play at 24 fps */
        fps_denom = MAX(fps_denom, 1);
        fps_nom = 24 * fps_denom;
    }
    
    uint32_t three_frames = 3 * 1000000 * fps_denom / fps_nom;

    mlv_play_frame_dividers[0] = mlv_play_frame_dividers[1] = mlv_play_frame_dividers[2] = three_frames / 3;
    switch(three_frames % 3)
    {
        case 2:
            mlv_play_frame_dividers[1]++;
        case 1:
            mlv_play_frame_dividers[0]++;
        default:
            break;
    }

    /* ensure the queue is empty */
    mlv_play_flush_queue(mlv_play_queue_fps);
    
    /* reset counters */
    mlv_play_frame_div_pos = 0;
    mlv_play_timer_stop = 0;
    mlv_play_frames_skipped = 0;
    
    /* and finally start timer in 1 us */
    SetHPTimerAfterNow(1, &mlv_play_fps_tick, &mlv_play_fps_tick, NULL);
}


static void mlv_play_mlv(char *filename, FILE **chunk_files, uint32_t chunk_count)
{
    uint32_t fps_timer_started = 0;
    uint32_t frame_size = 0;
    uint32_t frame_count = 0;
    mlv_xref_hdr_t *block_xref = NULL;
    mlv_lens_hdr_t lens_block;
    mlv_rawi_hdr_t rawi_block;
    mlv_rawc_hdr_t rawc_block;
    mlv_rtci_hdr_t wavi_block;
    mlv_rtci_hdr_t rtci_block;
    mlv_file_hdr_t main_header;

    void *mlv_play_decomp_buf = NULL;
    struct memSuite *mlv_play_decomp_suite = NULL;

    /* make sure there is no crap in stack variables */
    memset(&lens_block, 0x00, sizeof(mlv_lens_hdr_t));
    memset(&rawi_block, 0x00, sizeof(mlv_rawi_hdr_t));
    memset(&rawc_block, 0x00, sizeof(mlv_rawc_hdr_t));
    memset(&wavi_block, 0x00, sizeof(mlv_rawi_hdr_t));
    memset(&rtci_block, 0x00, sizeof(mlv_rtci_hdr_t));
    memset(&main_header, 0x00, sizeof(mlv_file_hdr_t));
    
    /* read footer information and update global variables, will seek automatically */
    if(chunk_count < 1 || !mlv_play_is_mlv(chunk_files[0]))
    {
        bmp_printf(FONT_LARGE, 30, 100, "Invalid MLV:", filename);
        bmp_printf(FONT_MED, 40, 100 + font_large.height + 1, filename);
        return;
    }
    
    /* load or create index file */
    block_xref = mlv_play_get_index(filename, chunk_files, chunk_count);
    if (!block_xref)
    {
        bmp_printf(FONT_LARGE, 30, 100, "Index error:", filename);
        bmp_printf(FONT_MED, 40, 100 + font_large.height + 1, filename);
        return;
    }

    mlv_xref_t *xrefs = (mlv_xref_t *)&(((uint8_t*)block_xref)[sizeof(mlv_xref_hdr_t)]);
    
    /* index building would print on screen */
    mlv_play_clear_screen();

    mlv_play_exact_fps = 1;                         /* V10: always real time */

    /* V10: frames still queued from the last clip go back unshown, and the renderer lets go of
     * the frame it held while paused (it kept showing the deleted clip's frame over the next one) */
    {
        uint32_t queued = 0;
        msg_queue_count(mlv_play_queue_render, &queued);
        while (queued > 0)
        {
            uint32_t stale = 0;
            if (!msg_queue_receive(mlv_play_queue_render, &stale, 10) && stale)
            {
                msg_queue_post(mlv_play_queue_empty, stale);
            }
            msg_queue_count(mlv_play_queue_render, &queued);
        }
        mlv_play_seek_gen++;
    }

    /* V10: the frames of the clip, for the timeline and scrubbing */
    {
        int32_t n = 0;
        for (uint32_t k = 0; k < block_xref->entryCount; k++)
            if (xrefs[k].frameType == MLV_FRAME_VIDF) n++;
        mlv_play_pos_total = n;
        mlv_play_pos_frame = -1;
        mlv_play_pos_fps1000 = 0;
        mlv_play_seek_done = mlv_play_seek_req;     /* a jump asked for in the last clip does not count */
    }
    int32_t vidf_ord = 0;                           /* which frame the next VIDF is */
    
    uint32_t block_xref_pos = 0;
    while(1)
    {
        /* after playback is finished, return to beginning and put into pause */
        if (block_xref_pos == block_xref->entryCount)
        {
            /* reset counter */
            block_xref_pos = 0;
            vidf_ord = 0;

            /* miscellaneous cleanup */
            mlv_play_flush_queue(mlv_play_queue_fps);
            mlv_play_info = (mlv_play_info == 1 ? 2 : mlv_play_info);

            mlv_play_paused = 1;
        }

        /* no not pause reader anymore, the renderer might still need a frame */
        //while(mlv_play_paused && !mlv_play_should_stop())
        //{
        //    msleep(100);
        //}

        /* there are various reasons why this read/play task should get stopped */
        if(mlv_play_should_stop())
        {
            break;
        }

        /* V10: scrubbing - jump to the frame asked for.  The frames already queued for the old
         * place go back unshown, and the renderer lets go of the frame it holds while paused. */
        if (mlv_play_seek_pending())
        {
            mlv_play_seek_done = mlv_play_seek_req;
            int32_t target = mlv_play_seek_target;
            if (mlv_play_pos_frame >= 0 && target >= 0 && target < mlv_play_pos_total)
            {
                int32_t n = 0;
                uint32_t k;
                for (k = 0; k < block_xref->entryCount; k++)
                {
                    if (xrefs[k].frameType != MLV_FRAME_VIDF) continue;
                    if (n == target) break;
                    n++;
                }
                if (k < block_xref->entryCount)
                {
                    /* count first: on the camera, waiting 0 ms on an empty queue waits for ever */
                    uint32_t queued = 0;
                    msg_queue_count(mlv_play_queue_render, &queued);
                    while (queued > 0)
                    {
                        uint32_t stale = 0;
                        if (!msg_queue_receive(mlv_play_queue_render, &stale, 10) && stale)
                        {
                            msg_queue_post(mlv_play_queue_empty, stale);
                        }
                        msg_queue_count(mlv_play_queue_render, &queued);
                    }
                    mlv_play_flush_queue(mlv_play_queue_fps);
                    block_xref_pos = k;
                    vidf_ord = target;
                    mlv_play_seek_gen++;
                }
            }
        }

        /* if in exact playback and this is a skippable VIDF frame */
        if(mlv_play_exact_fps)
        {
            if (xrefs[block_xref_pos].frameType == MLV_FRAME_VIDF)
            {
                uint32_t frames_to_skip = 0;
                msg_queue_count(mlv_play_queue_fps, &frames_to_skip);

                /* skip this frame if we are behind */
                if(frames_to_skip > 0)
                {
                    uint32_t temp = 0;
                    msg_queue_receive(mlv_play_queue_fps, &temp, 50);

                    mlv_play_frames_skipped++;
                    block_xref_pos++;
                    vidf_ord++;
                    continue;
                }
            }
        }
        else
        {
            /* if not, just keep the queue clean */
            mlv_play_flush_queue(mlv_play_queue_fps);
        }

        /* get the file and position of the next block */
        uint32_t in_file_num = xrefs[block_xref_pos].fileNumber;
        int64_t position = xrefs[block_xref_pos].frameOffset;
        
        /* select file and seek to the right position */
        FILE *in_file = chunk_files[in_file_num];
        
        /* use the common header structure to get file size */
        mlv_hdr_t buf;
        
        FIO_SeekSkipFile(in_file, position, SEEK_SET);
        if(FIO_ReadFile(in_file, &buf, sizeof(mlv_hdr_t)) != sizeof(mlv_hdr_t))
        {
            bmp_printf(FONT_MED, 30, 190, "File ends prematurely during block header");
            beep();
            msleep(1000);
            break;
        }
        FIO_SeekSkipFile(in_file, position, SEEK_SET);
        
        /* special case: if first block read, reset frame count as all MLVI blocks frame count will get accumulated */
        if(block_xref_pos == 0)
        {
            frame_count = 0;
        }
        
        /* file header */
        if(!memcmp(buf.blockType, "MLVI", 4))
        {
            mlv_file_hdr_t file_hdr;
            uint32_t hdr_size = MIN(sizeof(mlv_file_hdr_t), buf.blockSize);

            /* read the whole header block, but limit size to either our local type size or the written block size */
            if(FIO_ReadFile(in_file, &file_hdr, hdr_size) != (int32_t)hdr_size)
            {
                bmp_printf(FONT_MED, 30, 190, "File ends prematurely during MLVI");
                beep();
                msleep(1000);
                break;
            }

            frame_count += file_hdr.videoFrameCount;
            
            /* is this the first file? */
            if(file_hdr.fileNum == 0)
            {
                memcpy(&main_header, &file_hdr, sizeof(mlv_file_hdr_t));
                if (file_hdr.sourceFpsDenom)
                    mlv_play_pos_fps1000 = (uint32_t)((uint64_t) file_hdr.sourceFpsNom * 1000 / file_hdr.sourceFpsDenom);
            }
            else
            {
                /* no, its another chunk */
                if(main_header.fileGuid != file_hdr.fileGuid)
                {
                    bmp_printf(FONT_MED, 30, 190, "Error: GUID within the file chunks mismatch!");
                    beep();
                    msleep(1000);
                    break;
                }
            }
        }
        else if(!memcmp(buf.blockType, "LENS", 4))
        {
            if(FIO_ReadFile(in_file, &lens_block, sizeof(mlv_lens_hdr_t)) != sizeof(mlv_lens_hdr_t))
            {
                bmp_printf(FONT_MED, 30, 190, "File ends prematurely during LENS");
                beep();
                msleep(1000);
                break;
            }
        }
        else if(!memcmp(buf.blockType, "RTCI", 4))
        {
            if(FIO_ReadFile(in_file, &rtci_block, sizeof(mlv_rtci_hdr_t)) != sizeof(mlv_rtci_hdr_t))
            {
                bmp_printf(FONT_MED, 30, 190, "File ends prematurely during RTCI");
                beep();
                msleep(1000);
                break;
            }
        }
        else if(!memcmp(buf.blockType, "RAWI", 4))
        {
            if(FIO_ReadFile(in_file, &rawi_block, sizeof(mlv_rawi_hdr_t)) != sizeof(mlv_rawi_hdr_t))
            {
                bmp_printf(FONT_MED, 30, 190, "File ends prematurely during RAWI");
                beep();
                msleep(1000);
                break;
            }
            
            frame_size = rawi_block.xRes * rawi_block.yRes * rawi_block.raw_info.bits_per_pixel / 8;
            bits_per_pixel = rawi_block.raw_info.bits_per_pixel;
        }
        else if(!memcmp(buf.blockType, "RAWC", 4))
        {
            if(FIO_ReadFile(in_file, &rawc_block, sizeof(mlv_rawc_hdr_t)) != sizeof(mlv_rawc_hdr_t))
            {
                bmp_printf(FONT_MED, 30, 190, "File ends prematurely during RAWC");
                beep();
                msleep(1000);
                break;
            }
            binning_skipping_y = raw_capture_info.binning_y + raw_capture_info.skipping_y;
            binning_skipping_x = raw_capture_info.binning_x + raw_capture_info.skipping_x;
        }
        else if(!memcmp(buf.blockType, "WAVI", 4))
        {
            if(FIO_ReadFile(in_file, &wavi_block, sizeof(mlv_wavi_hdr_t)) != sizeof(mlv_wavi_hdr_t))
            {
                bmp_printf(FONT_MED, 30, 190, "File ends prematurely during WAVI");
                beep();
                msleep(1000);
                break;
            }
        }
        else if(!memcmp(buf.blockType, "AUDF", 4))
        {
            /* ToDo: new sound system calls here as soon its merged into unified */
        }
        else if(!memcmp(buf.blockType, "VIDF", 4))
        {
            mlv_vidf_hdr_t vidf_block;
            
            if(FIO_ReadFile(in_file, &vidf_block, sizeof(mlv_vidf_hdr_t)) != sizeof(mlv_vidf_hdr_t))
            {
                bmp_printf(FONT_MED, 30, 190, "File ends prematurely during VIDF");
                beep();
                msleep(1000);
                break;
            }
        
            frame_buf_t *buffer = NULL;
            
            /* now get a buffer from the queue (paused, none may come back until a jump frees them) */
            while (msg_queue_receive(mlv_play_queue_empty, &buffer, 100) && !mlv_play_should_stop() && !mlv_play_seek_pending());

            if (!buffer && !mlv_play_should_stop())
            {
                continue;       /* a jump was asked for: carry it out first (this block is read again later) */
            }

            if (mlv_play_should_stop())
            {
                /* if we also got a buffer, play nicely and give it back */
                if(buffer)
                {
                    msg_queue_post(mlv_play_queue_empty, (uint32_t) buffer);
                }
                break;
            }
            buffer->frameIndex = vidf_ord++;
            
            /* check if the queued buffer has the correct size */
            if(buffer->frameSize != frame_size)
            {
                /* the first few queued don't have anything allocated, so don't free */
                if(buffer->frameBuffer)
                {
                    fio_free(buffer->frameBuffer);
                }
                
                buffer->frameSize = frame_size;
                buffer->frameBuffer = fio_malloc(buffer->frameSize * 16 / 14 + 0x1000);
                buffer->frameBufferAligned = (void *) (((uint32_t)buffer->frameBuffer + 0x1000) & ~0xFFF);
            }

            if(!buffer->frameBuffer)
            {
                bmp_printf(FONT_MED, 30, 400, "allocation failed");
                beep();
                msleep(1000);
                break;
            }
            
            int32_t read_size = MIN(frame_size, vidf_block.blockSize - (sizeof(mlv_vidf_hdr_t) + vidf_block.frameSpace));
            void *read_buffer = buffer->frameBufferAligned;
            
            /* when we have LJ92 compressed video, read into a different buffer, decompressor will store it in the other one */
            if(main_header.videoClass & MLV_VIDEO_CLASS_FLAG_LJ92)
            {
                /* none allocated yet? do so */
                if(!mlv_play_decomp_buf)
                {
                    int mem_size = (buffer->frameSize + 0x1000) & ~0xFFF;
                    
                    /* keep in mind the address must be aligned, alloc a few k more */
                    mlv_play_decomp_buf = fio_malloc(mem_size + 0x1000);
                    if(!mlv_play_decomp_buf)
                    {
                        bmp_printf(FONT_MED, 20, 100, "failed to alloc mlv_play_decomp_buf");
                        msleep(10000);
                        return;
                    }
                    
                    mlv_play_decomp_suite = CreateMemorySuite(mlv_play_decomp_buf, mem_size, 0);
                    if(!mlv_play_decomp_suite)
                    {
                        bmp_printf(FONT_MED, 20, 100, "(failed inSuite)");
                        msleep(10000);
                        return;
                    }
                }
                
                /* reading into this one */
                read_buffer = mlv_play_decomp_buf;
            }
            
            /* safety check to make sure the format matches, but allow the saved block to be larger (some dummy data at the end of frame is allowed) */
            if((uint32_t)read_size > buffer->frameSize)
            {
                bmp_printf(FONT_MED, 30, 400, "ERROR 0x%X 0x%X 0x%X 0x%X 0x%X", read_size, frame_size, buffer->frameSize, vidf_block.frameSpace, vidf_block.blockSize);
                beep();
                msleep(10000);
                break;
            } 
            
            /* skip frame space */
            FIO_SeekSkipFile(in_file, position + sizeof(mlv_vidf_hdr_t) + vidf_block.frameSpace, SEEK_SET);

            /* finally read the raw data */
            if(FIO_ReadFile(in_file, read_buffer, read_size) != (int32_t)read_size)
            {
                bmp_printf(FONT_MED, 30, 190, "File ends prematurely during VIDF raw data");
                beep();
                msleep(1000);
                break;
            }
        
            /* update dimensions */
            buffer->xRes = rawi_block.xRes;
            buffer->yRes = rawi_block.yRes;
            buffer->xBinSkip = rawc_block.binning_x + rawc_block.skipping_x;
            buffer->yBinSkip = rawc_block.binning_y + rawc_block.skipping_y;
            buffer->bitDepth = rawi_block.raw_info.bits_per_pixel;
            buffer->blackLevel = rawi_block.raw_info.black_level;
            buffer->whiteLevel = rawi_block.raw_info.white_level;

            if(main_header.videoClass & MLV_VIDEO_CLASS_FLAG_LJ92)
            {
                int output_bpp = raw_twk_available() ? 16 : 14;
                int r = lossless_decompress_raw(
                    mlv_play_decomp_suite, buffer->frameBufferAligned,
                    rawi_block.xRes, rawi_block.yRes, 
                    output_bpp
                );

                if (r == -1)
                {
                    bmp_printf(FONT_MED, 20, 300, "(no decompression on this model)");
                }

                /* when we have lossless data, we decompressed it already to 16 bpp for raw_twk */
                if (output_bpp == 16)
                {
                    /* also raise black and white levels */
                    buffer->blackLevel = rawi_block.raw_info.black_level << (16 - rawi_block.raw_info.bits_per_pixel);
                    buffer->whiteLevel = rawi_block.raw_info.white_level << (16 - rawi_block.raw_info.bits_per_pixel);
                    buffer->bitDepth = 16;
                }
            }
            
            if((main_header.videoClass & 0x0F) != MLV_VIDEO_CLASS_RAW)
            {
                bmp_printf(FONT_MED, 20, 300, "(format not supported)");
            }
            else
            {
                /* fill strings to display */
                snprintf(buffer->messages.topLeft, SCREEN_MSG_LEN, "");
                snprintf(buffer->messages.topRight, SCREEN_MSG_LEN, "");

                /* no lens info for a manual lens without contacts (Canon still reports 50 mm then) */
                if(lens_block.timestamp && (lens_block.lensID || lens_block.lensName[0]))
                {
                    char *focusMode;
                    
                    if((lens_block.autofocusMode & 0x0F) != AF_MODE_MANUAL_FOCUS)
                    {
                        focusMode = "AF";
                    }
                    else
                    {
                        focusMode = "MF";
                    }
                    
                    if (lens_block.focalLength)
                        snprintf(buffer->messages.topRight, SCREEN_MSG_LEN, "%s   %d MM", lens_block.lensName, lens_block.focalLength);
                    else
                        snprintf(buffer->messages.topRight, SCREEN_MSG_LEN, "%s", lens_block.lensName);
                    (void) focusMode;
                }
                    
                if(rtci_block.timestamp)
                {
                    snprintf(buffer->messages.topLeft, SCREEN_MSG_LEN, "%02d.%02d.%04d %02d:%02d:%02d", rtci_block.tm_mon + 1, rtci_block.tm_mday, 1900 + rtci_block.tm_year, rtci_block.tm_hour, rtci_block.tm_min, rtci_block.tm_sec);
                }
                
                {
                    char fmt_text[48];
                    char fps_text[16];
                    mlv_play_format_text(fmt_text, sizeof(fmt_text), rawi_block.xRes, rawi_block.yRes);
                    mlv_play_fps_text(fps_text, sizeof(fps_text), main_header.sourceFpsNom, main_header.sourceFpsDenom);
                    snprintf(buffer->messages.botLeft, SCREEN_MSG_LEN, "%s  %s   %s%s%d BIT", mlv_play_short_name(filename), fmt_text, fps_text, fps_text[0] ? "   " : "", mlv_play_bit_depth(rawi_block.raw_info.bits_per_pixel, rawi_block.raw_info.white_level));
                }
                snprintf(buffer->messages.botRight, SCREEN_MSG_LEN, "%d/%d", vidf_block.frameNumber + 1, frame_count);
                mlv_play_fit_left(buffer->messages.botLeft, buffer->messages.botRight);
                
                
                if (mlv_play_exact_fps)
                {
                    if (!fps_timer_started)
                    {
                        mlv_play_start_fps_timer(main_header.sourceFpsNom, main_header.sourceFpsDenom);
                        fps_timer_started = 1;
                    }
                    
                    if (fps_timer_started)
                    {
                        /* wait till it is time to render */
                        uint32_t temp = 0;
                        while(msg_queue_receive(mlv_play_queue_fps, &temp, 50))
                        {
                            if(mlv_play_should_stop() || mlv_play_seek_pending())
                            {
                                break;
                            }
                        }
                    }
                }
                
                /* queue frame buffer for rendering, retry if queue is full (happens in pause or for slow rendering) */
                while(1)
                {
                    /* V10: a jump was asked for: this frame is from the old place */
                    if (mlv_play_seek_pending())
                    {
                        msg_queue_post(mlv_play_queue_empty, (uint32_t) buffer);
                        break;
                    }
                    if(msg_queue_post(mlv_play_queue_render, (uint32_t) buffer))
                    {
                        /* in case we could not pass the buffer and stop is requested, gibe back buffer here also */
                        if(mlv_play_should_stop())
                        {
                            msg_queue_post(mlv_play_queue_empty, (uint32_t) buffer);
                            break;      /* V10: given back once (it used to loop, handing it back again and again) */
                        }
                        else
                        {
                            msleep(10);
                        }
                    }
                    else
                    {
                        break;
                    }
                }
            }
        }
        block_xref_pos++;
    }
    
    if(fps_timer_started)
    {
        mlv_play_stop_fps_timer();
    }
    free(block_xref);
    
    /* free decompression stuff if needed */
    if(mlv_play_decomp_buf)
    {
        free(mlv_play_decomp_buf);
        mlv_play_decomp_buf = NULL;
    }
    
    if(mlv_play_decomp_suite)
    {
        DeleteMemorySuite(mlv_play_decomp_suite);
        mlv_play_decomp_suite = NULL;
    }
}

static void mlv_play_raw(char *filename, FILE **chunk_files, uint32_t chunk_count)
{
    uint32_t fps_timer_started = 0;
    uint32_t chunk_num = 0;

    mlv_play_exact_fps = 1;                         /* V10: always real time */

    /* V10: no timeline or scrubbing for the old .RAW files */
    mlv_play_pos_total = 0;
    mlv_play_pos_frame = -1;
    
    /* read footer information and update global variables, will seek automatically */
    if(chunk_count < 1 || !mlv_play_is_raw(chunk_files[chunk_count-1]))
    {
        bmp_printf(FONT_LARGE, 30, 100, "Invalid RAW:", filename);
        bmp_printf(FONT_MED, 40, 100 + font_large.height + 1, filename);
        return;
    }
    mlv_play_read_footer(chunk_files[chunk_count-1]);
    
    /* update OSD */
    msg_queue_post(mlv_play_queue_osd, (uint32_t) 0);
    
    int i = 0;
    while(1)
    {
        /* after playback is finished, return to beginning and put into pause */
        if (i == frame_count - 1)
        {
            /* reset counters */
            i = 0;
            chunk_num = 0;

            /* reset file pointers */
            for(uint32_t j = 0; j < chunk_count; j++)
            {
                FIO_SeekSkipFile(chunk_files[j], 0, SEEK_SET);
            }

            /* miscellaneous cleanup */
            mlv_play_flush_queue(mlv_play_queue_fps);
            mlv_play_info = (mlv_play_info == 1 ? 2 : mlv_play_info);

            mlv_play_paused = 1;
        }

        /* check if we are too slow */
        if(mlv_play_exact_fps)
        {
            uint32_t frames_to_skip = 0;
            msg_queue_count(mlv_play_queue_fps, &frames_to_skip);

            /* skip frame if we should play at exact fps and we already should be one frame farther */
            if(frames_to_skip > 0)
            {
                uint32_t temp = 0;
                msg_queue_receive(mlv_play_queue_fps, &temp, 50);

                int64_t here = FIO_SeekSkipFile(chunk_files[chunk_num], 0, SEEK_CUR);
                int64_t end  = FIO_SeekSkipFile(chunk_files[chunk_num], 0, SEEK_END);
                int64_t next = here + frame_size;
                if (next >= end)
                {
                    chunk_num++;
                    if (chunk_num < chunk_count)
                    {
                        FIO_SeekSkipFile(chunk_files[chunk_num], next - end, SEEK_SET);
                    }
                    else
                    {
                        break;
                    }
                }
                else
                {
                    FIO_SeekSkipFile(chunk_files[chunk_num], next, SEEK_SET);
                }

                mlv_play_frames_skipped++;
                i++;
                continue;
            }
        }
        else
        {
            /* if not, just keep the queue clean */
            mlv_play_flush_queue(mlv_play_queue_fps);
        }

        /* there are various reasons why this read/play task should get stopped */
        if(mlv_play_should_stop())
        {
            break;
        }
        
        frame_buf_t *buffer = NULL;
        
        while(mlv_play_paused && !mlv_play_should_stop())
        {
            msleep(100);
        }
        
        /* now get a buffer from the queue */
        while (msg_queue_receive(mlv_play_queue_empty, &buffer, 100) && !mlv_play_should_stop());
        
        if (mlv_play_should_stop())
        {
            break;
        }
        
        /* check if the queued buffer has the correct size */
        if((int32_t)buffer->frameSize != frame_size)
        {
            /* the first few queued dont have anything allocated, so dont free */
            if(buffer->frameBuffer)
            {
                free(buffer->frameBuffer);
            }
            
            buffer->frameSize = frame_size;
            buffer->frameBuffer = fio_malloc(buffer->frameSize);
        }

        if(!buffer->frameBuffer)
        {
            bmp_printf(FONT_MED, 30, 400, "allocation failed");
            beep();
            msleep(1000);
            break;
        }
        
        int32_t r = FIO_ReadFile(chunk_files[chunk_num], buffer->frameBuffer, frame_size);
        
        /* reading failed */
        if(r < 0)
        {
            bmp_printf(FONT_MED, 30, 400, "reading failed");
            beep();
            msleep(1000);
            break;
        }
        
        /* end of chunk reached */
        if (r != frame_size)
        {
            /* no more chunks to play */
            if((chunk_num + 1) >= chunk_count)
            {
                break;
            }
            
            /* read remaining block from next chunk */
            chunk_num++;
            int remain = frame_size - r;
            r = FIO_ReadFile(chunk_files[chunk_num], (void*)((uint32_t)buffer->frameBuffer + r), remain);
            
            /* it doesnt have enough data. thats enough errors... */
            if(r != remain)
            {
                bmp_printf(FONT_MED, 30, 400, "reading failed again");
                beep();
                msleep(1000);
                break;
            }
        }

        /* fill strings to display */
        snprintf(buffer->messages.topLeft, SCREEN_MSG_LEN, "");
        snprintf(buffer->messages.topRight, SCREEN_MSG_LEN, "");
            
        snprintf(buffer->messages.botLeft, SCREEN_MSG_LEN, "%s  %dx%d", mlv_play_short_name(filename), res_x, res_y);
        snprintf(buffer->messages.botRight, SCREEN_MSG_LEN, "%d/%d",  i+1, frame_count-1);
        mlv_play_fit_left(buffer->messages.botLeft, buffer->messages.botRight);
        
        
        /* update dimensions */
        buffer->xRes = res_x;
        buffer->yRes = res_y;
        buffer->bitDepth = 14;
        buffer->blackLevel = raw_info.black_level;
        buffer->whiteLevel = raw_info.white_level;
        
        if (mlv_play_exact_fps)
        {
            if (!fps_timer_started)
            {
                mlv_play_start_fps_timer(fps1000, 1000);
                fps_timer_started = 1;
            }

            if (fps_timer_started)
            {
                /* wait till it is time to render */
                uint32_t temp = 0;
                while(msg_queue_receive(mlv_play_queue_fps, &temp, 50))
                {
                    if(mlv_play_should_stop())
                    {
                        break;
                    }
                }
            }
        }

        /* requeue frame buffer for rendering */
        msg_queue_post(mlv_play_queue_render, (uint32_t) buffer);

        i++;
    }

    if(fps_timer_started)
    {
        mlv_play_stop_fps_timer();
    }
}

static void mlv_play(char *filename, FILE **chunk_files, uint32_t chunk_count)
{
    mlv_play_stopfile = 0;
    
    if(mlv_play_is_mlv(chunk_files[0]))
    {
        mlv_play_mlv(filename, chunk_files, chunk_count);
    }
    else
    {
        mlv_play_raw(filename, chunk_files, chunk_count);
    }
}

static void mlv_playlist_build_path(char *directory)
{
    struct fio_file file;
    struct fio_dirent * dirent = NULL;
    
    dirent = FIO_FindFirstEx(directory, &file);
    if(IS_ERROR(dirent))
    {
        return;
    }
    
    char *full_path = malloc(MAX_PATH);

    do
    {
        if(file.name[0] == '.')
        {
            continue;
        }

        snprintf(full_path, MAX_PATH, "%s%s", directory, file.name);
        
        /* do not recurse here, but enqueue next directory */
        if(file.mode & ATTR_DIRECTORY)
        {
            strcat(full_path, "/");
            
            msg_queue_post(mlv_playlist_scan_queue, (uint32_t) strdup(full_path));
        }
        else
        {
            char *suffix = &file.name[strlen(file.name) - 3];
            
            if(!strcmp("RAW", suffix) || !strcmp("MLV", suffix))
            {
                playlist_entry_t *entry = malloc(sizeof(playlist_entry_t));
                
                strncpy(entry->fullPath, full_path, sizeof(entry->fullPath));
                entry->fileSize = file.size;
                entry->timestamp = file.timestamp;
                
                /* update playlist */
                msg_queue_post(mlv_playlist_queue, (uint32_t) entry);
            }
        }
    }
    while(FIO_FindNextEx(dirent, &file) == 0);
    
    FIO_FindClose(dirent);
    free(full_path);
}

static void mlv_playlist_free()
{
    /* clear the playlist */
    mlv_playlist_entries = 0;
    if(mlv_playlist)
    {
        free(mlv_playlist);
    }
    mlv_playlist = NULL;
    
    /* clear items in queues */
    void *entry = NULL;
    while(!msg_queue_receive(mlv_playlist_queue, &entry, 50))
    {
        free(entry);
    }
    while(!msg_queue_receive(mlv_playlist_scan_queue, &entry, 50))
    {
        free(entry);
    }
}

static void mlv_playlist_build(uint32_t priv)
{
    playlist_entry_t *entry = NULL;
    
    /* clear the playlist */
    mlv_playlist_free();
    
    /* set up initial directories to scan. try to not recurse, but use scan and result queues */
    msg_queue_post(mlv_playlist_scan_queue, (uint32_t) strdup("A:/"));
    msg_queue_post(mlv_playlist_scan_queue, (uint32_t) strdup("B:/"));
    
    char *directory = NULL;
    while(!msg_queue_receive(mlv_playlist_scan_queue, &directory, 50))
    {
        mlv_playlist_build_path(directory);
        free(directory);
    }
    
    /* pre-allocate the number of enqueued playlist items */
    uint32_t msg_count = 0;
    msg_queue_count(mlv_playlist_queue, &msg_count);
    playlist_entry_t *playlist = malloc(msg_count * sizeof(playlist_entry_t));
    
    /* add all items */
    while(!msg_queue_receive(mlv_playlist_queue, &entry, 50))
    {
        playlist[mlv_playlist_entries++] = *entry;
        free(entry);
    }
    
    mlv_playlist = playlist;
}

static int32_t mlv_playlist_find(playlist_entry_t current)
{
    for(uint32_t pos = 0; pos < mlv_playlist_entries; pos++)
    {
        if(!strcmp(current.fullPath, mlv_playlist[pos].fullPath))
        {
            return pos;
        }
    }
    
    return -1;
}

static void mlv_playlist_delete(playlist_entry_t current)
{
    int32_t pos = mlv_playlist_find(current);
    
    if(pos >= 0)
    {
        uint32_t remaining = mlv_playlist_entries - pos - 1;
        memcpy(&mlv_playlist[pos], &mlv_playlist[pos+1], remaining * sizeof(playlist_entry_t));
        mlv_playlist_entries--;
    }
}

static playlist_entry_t mlv_playlist_next(playlist_entry_t current)
{
    playlist_entry_t ret;
    
    strcpy(ret.fullPath, "");
    
    int32_t pos = mlv_playlist_find(current);
    
    if(pos >= 0 && (uint32_t)(pos + 1) < mlv_playlist_entries)
    {
        ret = mlv_playlist[pos + 1];
    }
    
    return ret;
}

static playlist_entry_t mlv_playlist_prev(playlist_entry_t current)
{
    playlist_entry_t ret;
    
    strcpy(ret.fullPath, "");
    
    int32_t pos = mlv_playlist_find(current);
    
    if(pos > 0)
    {
        ret = mlv_playlist[pos - 1];
    }
    
    return ret;
}

static void mlv_play_leave_playback()
{
    mlv_play_render_abort = 1;
    
    while(mlv_play_rendering)
    {
        info_led_blink(1, 100, 100);
    }

    /* also let the OSD task finish (up to 2 s), so a quickly reopened player does not end up
     * with two of them sharing the key queue (SET would then sometimes show no controls) */
    for (int i = 0; i < 40 && mlv_play_osd_running; i++)
        msleep(50);
    
    /* clean up buffers - free memories and all buffers */
    while(1)
    {
        frame_buf_t *buffer = NULL;
        
        if(msg_queue_receive(mlv_play_queue_render, &buffer, 50) && msg_queue_receive(mlv_play_queue_empty, &buffer, 50))
        {
            break;
        }
        
        /* free allocated buffers */
        if(buffer->frameBuffer)
        {
            fio_free(buffer->frameBuffer);
        }
        
        free(buffer);
    }
    
    /* Powering off from the playback screen: Canon is already shutting down (sensor
     * cleaning).  Asking it to go back to Live View now (SetGUIRequestMode(0)) starts a
     * Live View session in the middle of the shutdown, and the camera hangs in sensor
     * cleaning until the battery door is opened.  Leave the mode alone in that case. */
    if (ml_shutdown_requested || sensor_cleaning)
    {
        return;
    }

    vram_clear_lv();
    exit_play_qr_mode();
}

static void mlv_play_enter_playback()
{
    /* prepare display */
    NotifyBoxHide();

    if (mlv_play_canon_play_pending)
    {
        /* opened with the PLAY key: Canon is entering playback by itself.  Wait for it (up to
         * 3 s) and do not request the mode change ourselves. */
        for (int i = 0; i < 30 && gui_state != GUISTATE_PLAYMENU; i++)
            msleep(100);
        mlv_play_canon_play_pending = 0;
        msleep(500);    /* let Canon's viewer settle and finish drawing before we take over */
        if (gui_state != GUISTATE_PLAYMENU)
            enter_play_mode();      /* Canon did not switch (should not happen): old way */
    }
    else
    {
        /* opened from the file manager: no PLAY key to pass on */
        enter_play_mode();
    }

    /* render task is slave and controlled via these variables */
    mlv_play_render_abort = 0;
    mlv_play_rendering = 1;
    task_create("mlv_play_render", 0x1d, 0x4000, mlv_play_render_task, NULL);
    task_create("mlv_play_osd_task", 0x15, 0x4000, mlv_play_osd_task, 0);
    
    mlv_play_zoom = 0;
    mlv_play_zoom_x_pct = 0;
    mlv_play_zoom_y_pct = 0;
    raw_twk_set_zoom(mlv_play_zoom, mlv_play_zoom_x_pct, mlv_play_zoom_y_pct);
    
    /* queue a few buffers that are not allocated yet */
    for(int num = 0; num < 3; num++)
    {
        frame_buf_t *buffer = malloc(sizeof(frame_buf_t));
        if (buffer)
        {
            buffer->frameSize = 0;
            buffer->frameBuffer = NULL;
            buffer->frameIndex = -1;
            
            msg_queue_post(mlv_play_queue_empty, (uint32_t) buffer);
        }
    }
    
    /* clear anything on screen */
    mlv_play_clear_screen();
}

/* ---------------------------------------------------------------------------------
 * Gallery (V10): the card's clips six to a page, newest first, each with a thumbnail,
 * its name, length and frame; a roll summary on top; the selected clip's details below.
 * It runs in mlv_play_task itself (no extra task: with the player open the EOS M's task
 * table is full), while the render and OSD tasks stand aside.  Thumbnails come from
 * gallery.h and are kept in a .MTH file beside each clip (made once, then read).
 * --------------------------------------------------------------------------------- */

#define GAL_PER_PAGE  6
#define GAL_CW        220     /* thumbnail cell on the 720 x 480 screen */
#define GAL_CH        124
#define GAL_X0        16
#define GAL_GX        14
#define GAL_IO_SIZE   512

extern WEAK_FUNC(ret_0) int mlv_lite_card_minutes_left(void);   /* mlv_lite: minutes + 1, 0 = unknown */

static gal_thm_hdr_t *gal_info = NULL;   /* per playlist entry */
static uint8_t *gal_known = NULL;        /* 0 not read yet, 1 read, 2 unreadable */
static uint8_t *gal_slot[GAL_PER_PAGE];  /* thumbnails of the page on screen */
static uint8_t gal_slot_state[GAL_PER_PAGE];  /* 0 to load, 1 shown, 2 no picture */
static uint8_t *gal_io = NULL;           /* small DMA buffer for header reads */
static int gal_n = 0;
static int gal_card_minutes = 0;          /* minutes + 1 left on the card, 0 = unknown */
static uint32_t gal_free_32k_at_open = 0; /* card space when the player opened (in Live View) */
static uint32_t gal_minutes_at_open = 0;
static int gal_rec709 = 0;
static int gal_summary_drawn = 0;
static int gal_probe_y[GAL_PER_PAGE];   /* Y left at each cell's centre (-1: none), see gal_intact */

/* layout, from the font height */
static int gal_fh, gal_head_line, gal_top, gal_row_pitch, gal_detail_y;

static void gal_layout(void)
{
    /* summary line on top, details line at the bottom, the two rows of clips centred between */
    gal_fh = font_med.height;
    gal_head_line = gal_fh + 11;
    gal_detail_y = 480 - gal_fh - 12;
    gal_row_pitch = GAL_CH + 2 * gal_fh + 18;
    int grid = gal_row_pitch + GAL_CH + 2 * gal_fh + 12;    /* top of row 1 to bottom of row 2's labels */
    int room = (gal_detail_y - 6) - (gal_head_line + 1);
    gal_top = gal_head_line + 1 + (room - grid) / 2 + 2;
}

static void gal_cell_xy(int i, int *x, int *y)
{
    *x = GAL_X0 + (i % 3) * (GAL_CW + GAL_GX);
    *y = gal_top + (i / 3) * gal_row_pitch;
}

/* ---- files ---- */

static int gal_read(FILE *f, int64_t pos, void *dst, int size)
{
    if (size > GAL_IO_SIZE) return 0;
    FIO_SeekSkipFile(f, pos, SEEK_SET);
    if (FIO_ReadFile(f, gal_io, size) != size) return 0;
    memcpy(dst, gal_io, size);
    return 1;
}

static void gal_mth_path(const char *mlv, char *out, int len)
{
    snprintf(out, len, "%s", mlv);
    int n = strlen(out);
    if (n >= 3) strcpy(out + n - 3, "MTH");
}

/* .M00, .M01 ... : count them, add their frames and bytes */
static void gal_add_chunks(const char *mlv, gal_thm_hdr_t *h, uint64_t *bytes)
{
    char p[MAX_PATH];
    snprintf(p, sizeof(p), "%s", mlv);
    int n = strlen(p);
    if (n < 3) return;

    for (int i = 0; i < 100; i++)
    {
        snprintf(p + n - 2, 3, "%02d", i);
        uint32_t size32 = 0;
        if (FIO_GetFileSize(p, &size32)) break;

        FILE *f = FIO_OpenFile(p, O_RDONLY | O_SYNC);
        if (!f) break;
        *bytes += FIO_SeekSkipFile(f, 0, SEEK_END);
        mlv_file_hdr_t m;
        if (gal_read(f, 0, &m, sizeof(m)) && !memcmp(m.fileMagic, "MLVI", 4))
        {
            h->frames += m.videoFrameCount;
        }
        FIO_CloseFile(f);
        h->chunks++;
    }
}

/* one frame -> thumbnail.  data at pos, size bytes; 1 = done */
static int gal_decode(FILE *f, int64_t pos, uint32_t size, int lj92, mlv_rawi_hdr_t *rawi,
                      int xbin, int ybin, uint8_t *thumb)
{
    int w = rawi->xRes, h = rawi->yRes, bpp = rawi->raw_info.bits_per_pixel;
    int black = rawi->raw_info.black_level, white = rawi->raw_info.white_level;

    if (w < 16 || h < 16 || w > 6000 || h > 4000 || bpp < 10 || bpp > 16 || white <= black)
    {
        return 0;
    }

    uint32_t out_size = lj92 ? (uint32_t)w * h * 2 : (uint32_t)w * h * bpp / 8;
    void *out_mem = fio_malloc(out_size + 0x1100);
    if (!out_mem) return 0;
    uint8_t *out = (uint8_t *)(((uint32_t)out_mem + 0xFFF) & ~0xFFF);
    int ok = 0;

    if (lj92)
    {
        int mem_size = (size + 0x1000) & ~0xFFF;
        void *comp = fio_malloc(mem_size + 0x1000);
        if (comp)
        {
            FIO_SeekSkipFile(f, pos, SEEK_SET);
            if (FIO_ReadFile(f, comp, size) == (int)size)
            {
                struct memSuite *suite = CreateMemorySuite(comp, mem_size, 0);
                if (suite)
                {
                    if (lossless_decompress_raw(suite, out, w, h, 16) >= 0)
                    {
                        int sh = 16 - bpp;
                        gal_render(out, w, h, 16, black << sh, white << sh, xbin, ybin, thumb, GAL_TW, GAL_TH, gal_rec709);
                        ok = 1;
                    }
                    DeleteMemorySuite(suite);
                }
            }
            fio_free(comp);
        }
    }
    else if (size >= out_size)
    {
        FIO_SeekSkipFile(f, pos, SEEK_SET);
        if (FIO_ReadFile(f, out, out_size) == (int)out_size)
        {
            gal_render(out, w, h, bpp, black, white, xbin, ybin, thumb, GAL_TW, GAL_TH, gal_rec709);
            ok = 1;
        }
    }

    fio_free(out_mem);
    return ok;
}

/* Timecode: the camera records it as one of the two sound channels and notes it nowhere else,
 * so listen to the clip's first second of sound with the same decoder as the live readout
 * (src/ltc-decode.h), on each channel.  A few good frames in a row = timecode. */
#define GAL_TC_BLOCKS 6
static int gal_has_timecode(FILE *f, mlv_wavi_hdr_t *w, int64_t *pos, uint32_t *size, int n,
                            uint32_t fps_nom, uint32_t fps_denom)
{
    int ch = w->channels;
    if (w->bitsPerSample != 16 || ch < 1 || ch > 2 || w->samplingRate < 8000) return 0;

    const uint32_t max = 48000 * 4;         /* up to a second of 16-bit stereo per block */
    int16_t *buf = fio_malloc(max);
    if (!buf) return 0;

    int fps1000 = fps_denom ? (int)((uint64_t)fps_nom * 1000 / fps_denom) : 24000;
    ltc_t t[2];
    for (int c = 0; c < 2; c++) ltc_init(&t[c], w->samplingRate, fps1000);

    for (int i = 0; i < n; i++)
    {
        uint32_t bytes = MIN(size[i], max) & ~(uint32_t)(2 * ch - 1);
        FIO_SeekSkipFile(f, pos[i], SEEK_SET);
        if (FIO_ReadFile(f, buf, bytes) != (int)bytes) break;
        for (int c = 0; c < ch; c++)
            ltc_feed(&t[c], buf + c, bytes / (2 * ch), ch);
    }
    fio_free(buf);
    return t[0].frames_ok >= 3 || (ch == 2 && t[1].frames_ok >= 3);
}

/* Reads a clip's headers into h; with thumb, also makes its thumbnail from a frame about a
 * second in.  Returns 1 if the headers were read; *pic = 1 if the thumbnail was made. */
static int gal_scan(playlist_entry_t *e, gal_thm_hdr_t *h, uint8_t *thumb, int *pic)
{
    memset(h, 0, sizeof(*h));
    *pic = 0;

    FILE *f = FIO_OpenFile(e->fullPath, O_RDONLY | O_SYNC);
    if (!f) return 0;
    int64_t fsize = FIO_SeekSkipFile(f, 0, SEEK_END);

    mlv_file_hdr_t mlvi;
    mlv_rawi_hdr_t rawi;
    mlv_rawc_hdr_t rawc;
    int have_mlvi = 0, have_rawi = 0, have_rawc = 0;
    int64_t vidf_pos = -1;
    uint32_t vidf_size = 0, target = 24;
    int64_t pos = 0;
    mlv_wavi_hdr_t wavi;
    int have_wavi = 0;
    int64_t audf_pos[GAL_TC_BLOCKS];
    uint32_t audf_size[GAL_TC_BLOCKS];
    int audf_n = 0;

    for (int n = 0; n < 600 && pos + 16 <= fsize; n++)
    {
        mlv_hdr_t b;
        if (!gal_read(f, pos, &b, sizeof(b)) || b.blockSize < sizeof(b)) break;

        if (!memcmp(b.blockType, "MLVI", 4))
        {
            have_mlvi = gal_read(f, pos, &mlvi, MIN(sizeof(mlvi), b.blockSize));
            if (have_mlvi) target = gal_thumb_frame(mlvi.videoFrameCount);
        }
        else if (!memcmp(b.blockType, "RAWI", 4))
        {
            have_rawi = gal_read(f, pos, &rawi, MIN(sizeof(rawi), b.blockSize));
        }
        else if (!memcmp(b.blockType, "RAWC", 4))
        {
            have_rawc = gal_read(f, pos, &rawc, MIN(sizeof(rawc), b.blockSize));
        }
        else if (!memcmp(b.blockType, "WAVI", 4))
        {
            h->flags |= GAL_FLAG_SOUND;
            have_wavi = gal_read(f, pos, &wavi, MIN(sizeof(wavi), b.blockSize));
        }
        else if (!memcmp(b.blockType, "AUDF", 4))
        {
            h->flags |= GAL_FLAG_SOUND;
            mlv_audf_hdr_t a;
            if (audf_n < GAL_TC_BLOCKS && gal_read(f, pos, &a, sizeof(a)) && b.blockSize > sizeof(a) + a.frameSpace)
            {
                audf_pos[audf_n] = pos + sizeof(a) + a.frameSpace;
                audf_size[audf_n] = b.blockSize - sizeof(a) - a.frameSpace;
                audf_n++;
            }
        }
        else if (!memcmp(b.blockType, "VIDF", 4))
        {
            mlv_vidf_hdr_t v;
            if (!gal_read(f, pos, &v, sizeof(v))) break;
            if (b.blockSize > sizeof(v) + v.frameSpace)
            {
                vidf_pos = pos + sizeof(v) + v.frameSpace;
                vidf_size = b.blockSize - sizeof(v) - v.frameSpace;
            }
            if (!thumb || v.frameNumber >= target) break;
        }
        pos += b.blockSize;
    }

    if (!have_mlvi || !have_rawi)
    {
        FIO_CloseFile(f);
        return 0;
    }

    memcpy(h->magic, "FGTH", 4);
    h->version = GAL_THM_VERSION;
    h->hdr_size = sizeof(*h);
    h->mlv_size = e->fileSize;
    h->mlv_time = e->timestamp;
    h->thumb_w = GAL_TW;
    h->thumb_h = GAL_TH;
    h->xres = rawi.xRes;
    h->yres = rawi.yRes;
    h->xbin = have_rawc ? rawc.binning_x + rawc.skipping_x : 1;
    h->ybin = have_rawc ? rawc.binning_y + rawc.skipping_y : 1;
    h->bits = mlv_play_bit_depth(rawi.raw_info.bits_per_pixel, rawi.raw_info.white_level);
    if (mlvi.videoClass & MLV_VIDEO_CLASS_FLAG_LJ92) h->flags |= GAL_FLAG_LJ92;
    if (mlvi.audioClass) h->flags |= GAL_FLAG_SOUND;
    h->fps_nom = mlvi.sourceFpsNom;
    h->fps_denom = mlvi.sourceFpsDenom;
    h->frames = mlvi.videoFrameCount;
    h->chunks = 1;

    uint64_t bytes = fsize;
    gal_add_chunks(e->fullPath, h, &bytes);
    h->bytes_lo = (uint32_t)bytes;
    h->bytes_hi = (uint32_t)(bytes >> 32);

    if (thumb && vidf_pos >= 0)
    {
        *pic = gal_decode(f, vidf_pos, vidf_size, h->flags & GAL_FLAG_LJ92, &rawi, h->xbin, h->ybin, thumb);
    }
    if (thumb && have_wavi && audf_n && gal_has_timecode(f, &wavi, audf_pos, audf_size, audf_n, h->fps_nom, h->fps_denom))
    {
        h->flags |= GAL_FLAG_TC;
    }
    FIO_CloseFile(f);
    return 1;
}

/* the saved thumbnail of a clip, if it is still the same clip.  thumb = NULL: header only */
static int gal_load(playlist_entry_t *e, gal_thm_hdr_t *h, uint8_t *thumb)
{
    char path[MAX_PATH];
    gal_mth_path(e->fullPath, path, sizeof(path));
    FILE *f = FIO_OpenFile(path, O_RDONLY | O_SYNC);
    if (!f) return 0;

    gal_thm_hdr_t t;
    int ok = gal_read(f, 0, &t, sizeof(t)) &&
             !memcmp(t.magic, "FGTH", 4) && t.version == GAL_THM_VERSION && t.hdr_size == sizeof(t) &&
             t.thumb_w == GAL_TW && t.thumb_h == GAL_TH &&
             t.mlv_size == e->fileSize && t.mlv_time == e->timestamp;
    if (ok && thumb)
    {
        FIO_SeekSkipFile(f, sizeof(t), SEEK_SET);
        ok = FIO_ReadFile(f, thumb, GAL_THM_BYTES) == GAL_THM_BYTES;
    }
    FIO_CloseFile(f);
    if (ok) *h = t;
    return ok;
}

static void gal_save(playlist_entry_t *e, gal_thm_hdr_t *h, uint8_t *thumb)
{
    char path[MAX_PATH];
    gal_mth_path(e->fullPath, path, sizeof(path));
    FILE *f = FIO_CreateFile(path);
    if (!f) return;
    memcpy(gal_io, h, sizeof(*h));
    int ok = FIO_WriteFile(f, gal_io, sizeof(*h)) == sizeof(*h) &&
             FIO_WriteFile(f, thumb, GAL_THM_BYTES) == GAL_THM_BYTES;
    FIO_CloseFile(f);
    if (!ok) FIO_RemoveFile(path);       /* card full: no half file left behind */
}

/* ---- screen ---- */

/* thumbnail (GAL_TW x GAL_TH) into a cell of the YUV picture; src NULL = dark grey */
static void gal_blit(const uint8_t *src, int bx, int by)
{
    struct vram_info *vr = get_yuv422_vram();
    if (!vr || !vr->vram) return;
    uint8_t *lv = vr->vram;

    int x0 = BM2LV_X(bx) & ~1, x1 = BM2LV_X(bx + GAL_CW) & ~1;
    int y0 = BM2LV_Y(by), y1 = BM2LV_Y(by + GAL_CH);
    int dw = x1 - x0, dh = y1 - y0;
    if (dw < 2 || dh < 2) return;
    int half = (dw * 2 <= GAL_TW + 2);       /* LCD: 2 source pixels per screen pixel, average */
    int probe = (bx - GAL_X0) / (GAL_CW + GAL_GX) + 3 * ((by - gal_top) / gal_row_pitch);

    for (int y = 0; y < dh; y++)
    {
        uint8_t *d = lv + LV(x0, y0 + y);
        if (!src)
        {
            for (int x = 0; x < dw; x += 2)
            {
                d[x * 2] = 0; d[x * 2 + 1] = 22; d[x * 2 + 2] = 0; d[x * 2 + 3] = 22;
            }
            continue;
        }
        int sy = (2 * y + 1) * GAL_TH / (2 * dh);
        int sy2 = half ? MIN(sy + 1, GAL_TH - 1) : sy;
        const uint8_t *r1 = src + sy * GAL_TW * 2;
        const uint8_t *r2 = src + sy2 * GAL_TW * 2;

        for (int x = 0; x < dw; x += 2)
        {
            int sx = ((2 * x + 1) * GAL_TW / (2 * dw)) & ~1;
            if (half)
            {
                int sb = MIN(sx + 2, GAL_TW - 2);
                const uint8_t *a = r1 + sx * 2, *b = r1 + sb * 2, *c = r2 + sx * 2, *e = r2 + sb * 2;
                d[x * 2 + 0] = (uint8_t)(((int8_t)a[0] + (int8_t)b[0] + (int8_t)c[0] + (int8_t)e[0]) / 4);
                d[x * 2 + 1] = (a[1] + a[3] + c[1] + c[3]) / 4;
                d[x * 2 + 2] = (uint8_t)(((int8_t)a[2] + (int8_t)b[2] + (int8_t)c[2] + (int8_t)e[2]) / 4);
                d[x * 2 + 3] = (b[1] + b[3] + e[1] + e[3]) / 4;
            }
            else
            {
                /* HDMI: each screen pixel takes the nearest thumbnail pixel; chroma from the
                 * pair the first one is in */
                int p0 = MIN((2 * x + 1) * GAL_TW / (2 * dw), GAL_TW - 1);
                int p1 = MIN((2 * x + 3) * GAL_TW / (2 * dw), GAL_TW - 1);
                const uint8_t *a = r1 + (p0 & ~1) * 2;
                d[x * 2 + 0] = a[0];
                d[x * 2 + 1] = r1[p0 * 2 + 1];
                d[x * 2 + 2] = a[2];
                d[x * 2 + 3] = r1[p1 * 2 + 1];
            }
        }
    }

    if (probe >= 0 && probe < GAL_PER_PAGE)
    {
        gal_probe_y[probe] = lv[LV(x0 + dw / 2, y0 + dh / 2) + 1];
    }
}

/* Canon's playback screen ("No image": the card holds no photos) can redraw itself over the
 * gallery; seen in the emulator after an arrow key.  The player's moving picture hides that at
 * once, but the gallery stands still, so it checks a few of its own pixels (the header line
 * and each thumbnail's centre) and repaints the page if they are gone. */
static int gal_intact(void)
{
    if (bmp_getpixel(360, gal_head_line) != UI_LINE) return 0;

    struct vram_info *vr = get_yuv422_vram();
    if (!vr || !vr->vram) return 1;
    for (int i = 0; i < GAL_PER_PAGE; i++)
    {
        if (gal_probe_y[i] < 0) continue;
        int x, y;
        gal_cell_xy(i, &x, &y);
        int x0 = BM2LV_X(x) & ~1, x1 = BM2LV_X(x + GAL_CW) & ~1;
        int y0 = BM2LV_Y(y), y1 = BM2LV_Y(y + GAL_CH);
        if (vr->vram[LV(x0 + (x1 - x0) / 2, y0 + (y1 - y0) / 2) + 1] != gal_probe_y[i]) return 0;
    }
    return 1;
}

static void gal_text(int x, int y, int fg, int bg, int align, const char *s)
{
    bmp_printf(FONT(FONT_MED, fg, bg) | align, x, y, "%s", s);
}

/* clip name without folder and extension */
static void gal_clip_name(int idx, char *out, int len)
{
    snprintf(out, len, "%s", mlv_play_short_name(mlv_playlist[idx].fullPath));
    char *dot = strrchr(out, '.');
    if (dot) *dot = 0;
}

/* a line of items, centred on the screen, each in its own colour */
static void gal_centred(int y, char (*items)[32], const int *colors, int n, int gap)
{
    int w = 0, k;
    for (k = 0; k < n; k++)
        if (items[k][0]) w += bmp_string_width(FONT_MED, items[k]) + gap;
    int x = (720 - (w - gap)) / 2;
    for (k = 0; k < n; k++)
    {
        if (!items[k][0]) continue;
        x += bmp_printf(FONT(FONT_MED, colors[k], COLOR_BLACK), x, y, "%s", items[k]) + gap;
    }
}

static void gal_draw_header(int sel)
{
    char it[3][32] = { "", "", "" };
    const int col[3] = { COLOR_WHITE, PB_GREY, PB_GREY };      /* PB_GREY differs on LCD and HDMI */
    int y = 8;
    bmp_fill(COLOR_BLACK, 0, 0, 720, gal_head_line);
    snprintf(it[0], sizeof(it[0]), "%d %s", gal_n, gal_n == 1 ? "CLIP" : "CLIPS");

    /* roll length, once every clip has been read */
    uint32_t total = 0;
    int all = 1;
    for (int i = 0; i < gal_n; i++)
    {
        if (!gal_known[i]) { all = 0; break; }
        if (gal_known[i] == 1)
            total += gal_seconds(gal_info[i].frames, gal_info[i].fps_nom, gal_info[i].fps_denom);
    }
    if (all && gal_n > 0)
    {
        char t[24];
        gal_total_text(t, sizeof(t), total);
        snprintf(it[1], sizeof(it[1]), "%s RECORDED", t);
        gal_summary_drawn = 1;
    }

    if (gal_card_minutes > 0)
    {
        snprintf(it[2], sizeof(it[2]), "%d MIN LEFT", gal_card_minutes - 1);
    }
    gal_centred(y, it, col, 3, 26);

    int pages = gal_pages(gal_n, GAL_PER_PAGE);
    if (pages > 1)
    {
        char s[16];
        snprintf(s, sizeof(s), "%d / %d", gal_page_of(sel, gal_n, GAL_PER_PAGE) + 1, pages);
        gal_text(720 - 16, y, PB_GREY, COLOR_BLACK, FONT_ALIGN_RIGHT, s);
    }
    bmp_fill(UI_LINE, 0, gal_head_line, 720, 1);
}

/* labels and the selection frame of one cell */
static void gal_draw_cell(int i, int idx, int selected)
{
    int x, y;
    gal_cell_xy(i, &x, &y);
    int lab_y = y + GAL_CH + 3;
    int lab_h = 2 * gal_fh + 9;
    int bg = selected ? PB_SEL : COLOR_BLACK;
    int fg = selected ? PB_SEL_TEXT : COLOR_WHITE;
    int fg2 = selected ? PB_SEL_TEXT : PB_GREY;

    /* frame around the thumbnail (or its absence), and the label panel */
    int edge = selected ? PB_SEL : COLOR_EMPTY;
    bmp_fill(edge, x - 3, y - 3, GAL_CW + 6, 3);
    bmp_fill(edge, x - 3, y, 3, GAL_CH);
    bmp_fill(edge, x + GAL_CW, y, 3, GAL_CH);
    bmp_fill(selected ? PB_SEL : COLOR_EMPTY, x - 3, y + GAL_CH, GAL_CW + 6, 3);
    bmp_fill(bg, x - 3, lab_y, GAL_CW + 6, lab_h);

    if (idx < 0 || idx >= gal_n) return;

    char name[40];
    gal_clip_name(idx, name, sizeof(name));
    gal_text(x + 4, lab_y + 3, fg, bg, 0, name);

    if (gal_known[idx] == 1)
    {
        gal_thm_hdr_t *h = &gal_info[idx];
        char s[40];
        uint32_t sec = gal_seconds(h->frames, h->fps_nom, h->fps_denom);
        if (!sec && h->frames) sec = 1;     /* under a second: 0:01, not 0:00 */
        if (sec)
        {
            gal_duration_text(s, sizeof(s), sec);
            gal_text(x + GAL_CW - 4, lab_y + 3, fg, bg, FONT_ALIGN_RIGHT, s);
        }
        mlv_play_format_text(s, sizeof(s), h->xres, h->yres);
        /* never wider than the cell */
        int len = strlen(s);
        while (len > 3 && bmp_string_width(FONT_MED, s) > GAL_CW - 8) s[--len] = 0;
        gal_text(x + 4, lab_y + gal_fh + 5, fg2, bg, 0, s);
    }
}

static void gal_draw_details(int idx)
{
    bmp_fill(COLOR_BLACK, 0, gal_detail_y - 5, 720, 480 - (gal_detail_y - 5));
    bmp_fill(UI_LINE, 0, gal_detail_y - 6, 720, 1);
    if (idx < 0 || idx >= gal_n || gal_known[idx] != 1) return;

    gal_thm_hdr_t *h = &gal_info[idx];
    char s[5][32];
    const int col[5] = { COLOR_WHITE, COLOR_WHITE, COLOR_WHITE, COLOR_WHITE, COLOR_WHITE };
    snprintf(s[0], sizeof(s[0]), "%dx%d", h->xres, h->yres);
    snprintf(s[1], sizeof(s[1]), "%d BIT", h->bits);
    mlv_play_fps_text(s[2], sizeof(s[2]), h->fps_nom, h->fps_denom);
    snprintf(s[3], sizeof(s[3]), "%s", (h->flags & GAL_FLAG_TC) ? "TIMECODE" : (h->flags & GAL_FLAG_SOUND) ? "SOUND" : "NO SOUND");
    gal_size_text(s[4], sizeof(s[4]), ((uint64_t)h->bytes_hi << 32) | h->bytes_lo);

    gal_centred(gal_detail_y, s, col, 5, 26);
}

/* the whole page: picture area cleared, cells marked for loading */
static void gal_draw_page(int sel)
{
    int first = gal_page_start(gal_page_of(sel, gal_n, GAL_PER_PAGE), gal_n, GAL_PER_PAGE);
    int end = gal_page_end(gal_page_of(sel, gal_n, GAL_PER_PAGE), gal_n, GAL_PER_PAGE);
    vram_clear_lv();
    clrscr();
    gal_draw_header(sel);
    for (int i = 0; i < GAL_PER_PAGE; i++)
    {
        int idx = first + i;
        gal_probe_y[i] = -1;
        gal_slot_state[i] = (idx < end) ? 0 : 1;
        if (idx < end)
        {
            int x, y;
            gal_cell_xy(i, &x, &y);
            gal_blit(NULL, x, y);
        }
        gal_draw_cell(i, idx < end ? idx : -1, idx == sel);
    }
    gal_draw_details(sel);
}

/* labels only (after a dialog covered them); the thumbnails are still in the YUV picture */
static void gal_redraw_labels(int sel)
{
    int first = gal_page_start(gal_page_of(sel, gal_n, GAL_PER_PAGE), gal_n, GAL_PER_PAGE);
    int end = gal_page_end(gal_page_of(sel, gal_n, GAL_PER_PAGE), gal_n, GAL_PER_PAGE);
    clrscr();
    gal_draw_header(sel);
    for (int i = 0; i < GAL_PER_PAGE; i++)
    {
        int idx = first + i;
        gal_draw_cell(i, idx < end ? idx : -1, idx == sel);
        if (idx < end && gal_slot_state[i] == 2)
        {
            int x, y;
            gal_cell_xy(i, &x, &y);
            gal_text(x + GAL_CW / 2, y + GAL_CH / 2 - gal_fh / 2, PB_GREY, COLOR_BLACK, FONT_ALIGN_CENTER, "NO PREVIEW");
        }
    }
    gal_draw_details(sel);
}

/* the page again from memory, after Canon drew over it */
static void gal_repaint(int sel)
{
    int first = gal_page_start(gal_page_of(sel, gal_n, GAL_PER_PAGE), gal_n, GAL_PER_PAGE);
    int end = gal_page_end(gal_page_of(sel, gal_n, GAL_PER_PAGE), gal_n, GAL_PER_PAGE);
    vram_clear_lv();
    for (int i = 0; i < GAL_PER_PAGE; i++)
    {
        int idx = first + i;
        if (idx >= end) continue;
        int x, y;
        gal_cell_xy(i, &x, &y);
        gal_blit(gal_slot_state[i] == 1 ? gal_slot[i] : NULL, x, y);
    }
    gal_redraw_labels(sel);
}

/* one piece of background work; returns 0 when there is nothing left */
static int gal_work(int sel)
{
    int first = gal_page_start(gal_page_of(sel, gal_n, GAL_PER_PAGE), gal_n, GAL_PER_PAGE);
    int end = gal_page_end(gal_page_of(sel, gal_n, GAL_PER_PAGE), gal_n, GAL_PER_PAGE);

    /* the thumbnails on screen first */
    for (int i = 0; i < GAL_PER_PAGE; i++)
    {
        int idx = first + i;
        if (idx >= end || gal_slot_state[i]) continue;

        playlist_entry_t *e = &mlv_playlist[idx];
        int pic = 0;
        if (gal_load(e, &gal_info[idx], gal_slot[i]))
        {
            pic = 1;
            gal_known[idx] = 1;
        }
        else if (gal_scan(e, &gal_info[idx], gal_slot[i], &pic))
        {
            gal_known[idx] = 1;
            if (pic) gal_save(e, &gal_info[idx], gal_slot[i]);
        }
        else
        {
            gal_known[idx] = 2;
        }

        int x, y;
        gal_cell_xy(i, &x, &y);
        gal_slot_state[i] = pic ? 1 : 2;
        if (pic)
        {
            gal_blit(gal_slot[i], x, y);
        }
        else
        {
            gal_text(x + GAL_CW / 2, y + GAL_CH / 2 - gal_fh / 2, PB_GREY, COLOR_BLACK, FONT_ALIGN_CENTER, "NO PREVIEW");
        }
        gal_draw_cell(i, idx, idx == sel);
        if (idx == sel) gal_draw_details(sel);
        return 1;
    }

    /* then the rest of the card, for the roll length */
    for (int idx = 0; idx < gal_n; idx++)
    {
        if (gal_known[idx]) continue;
        int pic;
        playlist_entry_t *e = &mlv_playlist[idx];
        gal_known[idx] = (gal_load(e, &gal_info[idx], NULL) || gal_scan(e, &gal_info[idx], NULL, &pic)) ? 1 : 2;
        return 1;
    }

    if (!gal_summary_drawn)
    {
        gal_draw_header(sel);
    }
    return 0;
}

/* Minutes left: mlv_lite works it out only in Live View (it needs the running frame rate), so
 * the player asks it on opening (gal_note_card); here it is scaled to the space free now,
 * which changes when clips are deleted. */
static void gal_note_card(void)
{
    gal_minutes_at_open = mlv_lite_card_minutes_left();
    gal_free_32k_at_open = get_free_space_32k(get_shooting_card());
}

static int gal_minutes_now(void)
{
    if (gal_minutes_at_open <= 1 || !gal_free_32k_at_open)
    {
        return gal_minutes_at_open;
    }
    uint32_t now = get_free_space_32k(get_shooting_card());
    uint64_t m = (uint64_t)(gal_minutes_at_open - 1) * now / gal_free_32k_at_open;
    return (int)MIN(m, 9999) + 1;
}

static int gal_should_leave(void)
{
    return ml_shutdown_requested || sensor_cleaning || gui_state != GUISTATE_PLAYMENU ||
           mlv_play_render_abort || !mlv_play_rendering;
}

/* Delete confirmation, starting on Cancel.  1 = delete */
static int gal_confirm_delete(int idx)
{
    char name[40], s[64];
    gal_clip_name(idx, name, sizeof(name));
    int x0 = 100, x1 = 620, y0 = 130, y1 = 350;
    int choice = 0;

    bmp_fill(UI_LINE, x0 - 1, y0 - 1, x1 - x0 + 2, y1 - y0 + 2);
    bmp_fill(COLOR_BLACK, x0, y0, x1 - x0, y1 - y0);
    snprintf(s, sizeof(s), "Delete %s?", name);
    bmp_printf(FONT(FONT_LARGE, COLOR_WHITE, COLOR_BLACK) | FONT_ALIGN_CENTER, 360, y0 + 22, "%s", s);
    gal_text(360, y0 + 34 + font_large.height, PB_GREY, COLOR_BLACK, FONT_ALIGN_CENTER, "The clip and its thumbnail will be removed.");
    gal_text(360, y0 + 38 + font_large.height + gal_fh, PB_GREY, COLOR_BLACK, FONT_ALIGN_CENTER, "This cannot be undone.");

    int next_check = get_ms_clock() + 100;
    while (1)
    {
        /* Canon drew over the gallery and the dialog (holding TRASH on the camera did that):
         * the page again, then the dialog */
        if ((int)(get_ms_clock() - next_check) >= 0)
        {
            next_check = get_ms_clock() + 100;
            if (!gal_intact())
            {
                gal_repaint(idx);
                bmp_fill(UI_LINE, x0 - 1, y0 - 1, x1 - x0 + 2, y1 - y0 + 2);
                bmp_fill(COLOR_BLACK, x0, y0, x1 - x0, y1 - y0);
                bmp_printf(FONT(FONT_LARGE, COLOR_WHITE, COLOR_BLACK) | FONT_ALIGN_CENTER, 360, y0 + 22, "%s", s);
                gal_text(360, y0 + 34 + font_large.height, PB_GREY, COLOR_BLACK, FONT_ALIGN_CENTER, "The clip and its thumbnail will be removed.");
                gal_text(360, y0 + 38 + font_large.height + gal_fh, PB_GREY, COLOR_BLACK, FONT_ALIGN_CENTER, "This cannot be undone.");
            }
        }

        /* buttons */
        int by = y1 - 30 - font_large.height;
        int bh = font_large.height + 14;
        for (int k = 0; k < 2; k++)
        {
            int bx = k ? 380 : 170;
            int on = (choice == k);
            bmp_fill(on ? PB_SEL : COLOR_BLACK, bx, by, 170, bh);
            bmp_printf(FONT(FONT_LARGE, on ? PB_SEL_TEXT : COLOR_WHITE, on ? PB_SEL : COLOR_BLACK) | FONT_ALIGN_CENTER,
                       bx + 85, by + 7, "%s", k ? "Delete" : "Cancel");
        }

        uint32_t key = 0;
        if (gal_should_leave()) return 0;
        if (msg_queue_receive(mlv_play_queue_osd, &key, 50)) continue;

        switch (key)
        {
            case MODULE_KEY_PRESS_LEFT: case MODULE_KEY_PRESS_RIGHT:
            case MODULE_KEY_WHEEL_LEFT: case MODULE_KEY_WHEEL_RIGHT:
            case MODULE_KEY_WHEEL_UP:   case MODULE_KEY_WHEEL_DOWN:
                choice = !choice;
                break;
            case MODULE_KEY_PRESS_SET: case MODULE_KEY_JOY_CENTER:
                return choice;
            case MODULE_KEY_MENU: case MODULE_KEY_TRASH: case MODULE_KEY_PLAY:
                return 0;
        }
    }
}

/* removes clip idx (files and playlist entry); 1 = done */
static int gal_delete(int idx)
{
    playlist_entry_t e = mlv_playlist[idx];
    int ok = mlv_play_delete_work(e.fullPath);
    if (!ok)
    {
        uint32_t size;
        if (!FIO_GetFileSize(e.fullPath, &size)) return 0;    /* still there: nothing changed */
    }
    mlv_playlist_delete(e);
    int rest = gal_n - idx - 1;
    memmove(&gal_info[idx], &gal_info[idx + 1], rest * sizeof(gal_info[0]));
    memmove(&gal_known[idx], &gal_known[idx + 1], rest);
    gal_n--;
    return ok;
}

static void gal_free(void)
{
    for (int i = 0; i < GAL_PER_PAGE; i++)
    {
        if (gal_slot[i]) fio_free(gal_slot[i]);
        gal_slot[i] = NULL;
    }
    if (gal_io) fio_free(gal_io);
    if (gal_info) free(gal_info);
    if (gal_known) free(gal_known);
    gal_io = NULL; gal_info = NULL; gal_known = NULL;
}

/* The gallery.  Returns the playlist index to play, or -1 to leave the player. */
/* the render and OSD tasks stand aside (each within a second) */
static void gal_take_over(void)
{
    mlv_play_gal_osd_ack = mlv_play_gal_render_ack = 0;
    mlv_play_in_gallery = 1;
    msg_queue_post(mlv_play_queue_osd, 0);
    for (int i = 0; i < 75; i++)
    {
        if ((mlv_play_gal_osd_ack || !mlv_play_osd_running) && (mlv_play_gal_render_ack || !mlv_play_rendering)) break;
        msleep(20);
    }
}

/* V10: no clips on the card: the gallery with NO CLIPS in the middle (it used to flash a message
 * and go straight back).  MENU, PLAY or SET leave. */
static void gal_draw_empty(void)
{
    vram_clear_lv();
    clrscr();
    gal_draw_header(0);
    gal_text(360, 200, COLOR_WHITE, COLOR_BLACK, FONT_ALIGN_CENTER, "NO CLIPS");
    gal_text(360, 200 + gal_fh + 10, PB_GREY, COLOR_BLACK, FONT_ALIGN_CENTER, "RECORDED CLIPS SHOW UP HERE");
    gal_draw_details(-1);
}

static void gal_run_empty(void)
{
    gal_n = 0;
    gal_take_over();
    gal_card_minutes = gal_minutes_now();
    gal_layout();
    for (int i = 0; i < GAL_PER_PAGE; i++) gal_probe_y[i] = -1;
    gal_draw_empty();

    int next_check = get_ms_clock() + 100;
    while (!gal_should_leave())
    {
        if ((int)(get_ms_clock() - next_check) >= 0)
        {
            next_check = get_ms_clock() + 100;
            if (!gal_intact()) gal_draw_empty();       /* Canon drew over it */
        }
        uint32_t key = 0;
        if (msg_queue_receive(mlv_play_queue_osd, &key, 50)) continue;
        if (key == MODULE_KEY_MENU || key == MODULE_KEY_PLAY ||
            key == MODULE_KEY_PRESS_SET || key == MODULE_KEY_JOY_CENTER) break;
    }

    vram_clear_lv();
    clrscr();
    mlv_play_in_gallery = 0;
}

static int gal_run(int sel)
{
    gal_n = mlv_playlist_entries;
    if (gal_n <= 0) return -1;
    sel = COERCE(sel, 0, gal_n - 1);

    gal_info = malloc(gal_n * sizeof(gal_info[0]));
    gal_known = malloc(gal_n);
    gal_io = fio_malloc(GAL_IO_SIZE);
    int ok = gal_info && gal_known && gal_io;
    for (int i = 0; i < GAL_PER_PAGE; i++)
    {
        gal_slot[i] = ok ? fio_malloc(GAL_THM_BYTES) : NULL;
        if (!gal_slot[i]) ok = 0;
    }
    if (!ok)
    {
        /* not enough memory: play the clip, as the player did before the gallery */
        gal_free();
        return sel;
    }
    memset(gal_known, 0, gal_n);
    memset(gal_info, 0, gal_n * sizeof(gal_info[0]));

    gal_take_over();

    {
        uint32_t t = rgb2yuv422(0, 255, 0);      /* BT.601 Y 149, BT.709 Y 182 */
        gal_rec709 = ((t >> 8) & 0xFF) > 165;
    }
    gal_card_minutes = gal_minutes_now();
    gal_summary_drawn = 0;
    gal_layout();
    gal_draw_page(sel);

    int result = -1;
    int busy = 1;
    int next_check = get_ms_clock() + 100;
    while (1)
    {
        if (gal_should_leave()) { result = -1; break; }

        if ((int)(get_ms_clock() - next_check) >= 0)
        {
            next_check = get_ms_clock() + 100;
            if (!gal_intact())
            {
                gal_repaint(sel);
            }
        }

        uint32_t key = 0;
        if (msg_queue_receive(mlv_play_queue_osd, &key, busy ? 10 : 50))
        {
            if (busy) busy = gal_work(sel);
            continue;
        }

        int old = sel;
        switch (key)
        {
            case MODULE_KEY_PRESS_RIGHT: case MODULE_KEY_WHEEL_RIGHT: case MODULE_KEY_WHEEL_DOWN:
                sel = gal_step(sel, gal_n, GAL_PER_PAGE, 3, 1, 0);
                break;
            case MODULE_KEY_PRESS_LEFT: case MODULE_KEY_WHEEL_LEFT: case MODULE_KEY_WHEEL_UP:
                sel = gal_step(sel, gal_n, GAL_PER_PAGE, 3, -1, 0);
                break;
            case MODULE_KEY_PRESS_DOWN:
                sel = gal_step(sel, gal_n, GAL_PER_PAGE, 3, 0, 1);
                break;
            case MODULE_KEY_PRESS_UP:
                sel = gal_step(sel, gal_n, GAL_PER_PAGE, 3, 0, -1);
                break;
            case MODULE_KEY_PRESS_SET: case MODULE_KEY_JOY_CENTER:
                result = sel;
                goto done;
            case MODULE_KEY_MENU: case MODULE_KEY_PLAY:
                result = -1;
                goto done;
            case MODULE_KEY_TRASH:
                if (gal_confirm_delete(sel))
                {
                    bmp_fill(COLOR_BLACK, 100, 130, 520, 220);
                    gal_text(360, 230, COLOR_WHITE, COLOR_BLACK, FONT_ALIGN_CENTER, "Deleting...");
                    int done_ok = gal_delete(sel);
                    if (gal_n <= 0) { result = -1; goto done; }
                    if (!done_ok)
                    {
                        mlv_play_show_dlg(2000, "Delete failed.");
                    }
                    sel = MIN(sel, gal_n - 1);
                    gal_summary_drawn = 0;
                    gal_card_minutes = gal_minutes_now();
                    gal_draw_page(sel);
                    busy = 1;
                }
                else
                {
                    gal_redraw_labels(sel);
                }
                continue;
        }

        if (sel != old)
        {
            if (gal_page_of(sel, gal_n, GAL_PER_PAGE) != gal_page_of(old, gal_n, GAL_PER_PAGE))
            {
                gal_draw_page(sel);
                busy = 1;
            }
            else
            {
                int first = gal_page_start(gal_page_of(sel, gal_n, GAL_PER_PAGE), gal_n, GAL_PER_PAGE);
                gal_draw_cell(old - first, old, 0);
                gal_draw_cell(sel - first, sel, 1);
                gal_draw_details(sel);
            }
        }
    }

done:
    gal_free();
    vram_clear_lv();
    clrscr();
    mlv_play_in_gallery = 0;
    return result;
}

/* oldest clip first, the newest last (file time, then name): the order of the gallery (which
 * opens on the newest) and of << >> (>> = the next clip recorded) */
static void gal_sort_playlist(void)
{
    for (uint32_t i = 1; i < mlv_playlist_entries; i++)
    {
        playlist_entry_t t = mlv_playlist[i];
        int j = i - 1;
        while (j >= 0 && (mlv_playlist[j].timestamp > t.timestamp ||
               (mlv_playlist[j].timestamp == t.timestamp && strcmp(mlv_playlist[j].fullPath, t.fullPath) > 0)))
        {
            mlv_playlist[j + 1] = mlv_playlist[j];
            j--;
        }
        mlv_playlist[j + 1] = t;
    }
}

static int gal_find(const char *path)
{
    for (uint32_t i = 0; i < mlv_playlist_entries; i++)
        if (!strcmp(mlv_playlist[i].fullPath, path)) return i;
    return -1;
}

static struct semaphore * mlv_play_sem = 0;

static void mlv_play_task(void *priv)
{
    /* we will later restore that value */
    int old_black_level = raw_info.black_level;
    int old_white_level = raw_info.white_level;
    int old_bits_per_pixel = raw_info.bits_per_pixel;
    
    if (take_semaphore(mlv_play_sem, 100))
    {
        NotifyBox(2000, "mlv_play already running");
        beep();
        return;
    }
    
    FILE **chunk_files = NULL;
    uint32_t chunk_count = 0;
    char *filename = (char *)priv;

    /* opened with PLAY: the gallery first (the newest clip selected).  Opened on a file from
     * the file manager: that file plays, and MENU then shows the gallery. */
    int show_gallery = (filename == NULL);
    int gal_sel = -1;
    mlv_play_return_to_gallery = 0;
    
    /* playback at last recorded file */
    if(!filename)
    {
        if(mlv_movie_filename && strlen(mlv_movie_filename))
        {
            filename = mlv_movie_filename;
        }
        else if(raw_movie_filename && strlen(raw_movie_filename))
        {
            filename = raw_movie_filename;
        }
    }

    /* still in Live View: how many minutes the card holds at the current settings */
    gal_note_card();

    /* get into Canon's PLAY mode */
    mlv_play_enter_playback();

    /* create playlist */
    mlv_play_show_dlg(0, "Building playlist...");
    mlv_playlist_build(0);
    gal_sort_playlist();
    mlv_play_show_dlg(0, 0);
    
    if (filename)
    {
        uint32_t size = 0;
        /* is this file still available? if not, show dialog and return */
        
        if (show_gallery)
        {
            /* the last clip recorded, selected in the gallery (if it is still there; else the newest) */
            gal_sel = gal_find(filename);
            if (gal_sel < 0) gal_sel = MAX((int) mlv_playlist_entries - 1, 0);
            filename = 0;
        }
        else if(FIO_GetFileSize(filename, &size))
        {
            char msg[50];
            snprintf(msg, sizeof(msg), "%s\nnot found", strrchr(filename, '/')+1);
            mlv_play_show_dlg(4000, msg);
            
            /* try to play the first file instead */
            filename = 0;
        }
        else
        {
            strcpy(mlv_play_current_filename, filename);
        }
    }

    /* if called with NULL, or the requested file was not found: the gallery */
    if(!filename)
    {
        if(mlv_playlist_entries <= 0)
        {
            gal_run_empty();
            goto cleanup;
        }
        show_gallery = 1;
        if (gal_sel < 0) gal_sel = mlv_playlist_entries - 1;    /* the newest */
    }
    
    do
    {
        if (show_gallery)
        {
            int pick = gal_run(gal_sel);
            if (pick < 0)
            {
                /* V10: the last clip was just deleted in the gallery: the empty gallery */
                if (mlv_playlist_entries <= 0 && !gal_should_leave())
                {
                    gal_run_empty();
                }
                goto cleanup;
            }
            gal_sel = pick;
            strncpy(mlv_play_current_filename, mlv_playlist[pick].fullPath, sizeof(mlv_play_current_filename));
            show_gallery = 0;
        }

        if(!strlen(mlv_play_current_filename))
        {
            goto cleanup;
        }
        
        strcpy(mlv_play_next_filename, "");
        
        /* open all chunks of that movie file */
        chunk_files = mlv_play_load_chunks(mlv_play_current_filename, &chunk_count);

        if(!chunk_files || !chunk_count)
        {
            bmp_printf(FONT_MED, 30, 190, "failed to load chunks");
            beep();
            msleep(1000);
            goto cleanup;
        }
        
        /* clear anything on screen */
        mlv_play_clear_screen();
        
        /* ok now start real playback routines */
        mlv_play(mlv_play_current_filename, chunk_files, chunk_count);
        mlv_play_close_chunks(chunk_files, chunk_count);
        
        /* all files closed, anything to delete? */
        mlv_play_delete_if_requested();
        
        /* playback finished. wait until... hmm.. something happens */
        while(!strlen(mlv_play_next_filename) && !mlv_play_should_stop() && !mlv_play_return_to_gallery)
        {
            msleep(100);
        }

        /* anything more to delete? */
        mlv_play_delete_if_requested();

        /* MENU: back to the gallery, on the clip just played (or the next one, if it was deleted) */
        if (mlv_play_return_to_gallery)
        {
            mlv_play_return_to_gallery = 0;
            mlv_play_stopfile = 0;
            int at = gal_find(mlv_play_current_filename);
            if (at < 0) at = gal_find(mlv_play_next_filename);
            if (at < 0) at = (int) mlv_playlist_entries - 1;    /* the newest */
            gal_sel = MAX(at, 0);
            strcpy(mlv_play_next_filename, "");
            if (mlv_playlist_entries <= 0)
            {
                break;
            }
            show_gallery = 1;
            continue;
        }

        strncpy(mlv_play_current_filename, mlv_play_next_filename, sizeof(mlv_play_next_filename));

        /* stop file request was handled, if there was any */
        mlv_play_stopfile = 0;

    } while(!mlv_play_should_stop());
    
cleanup:
    mlv_playlist_free();
    mlv_play_leave_playback();
    mlv_play_delete_requested = 0;
    mlv_play_osd_delete_selected = 0;
    give_semaphore(mlv_play_sem);
    
    /* undo black and white level change */
    raw_info.black_level = old_black_level;
    raw_info.white_level = old_white_level;
    raw_info.bits_per_pixel = old_bits_per_pixel;
}


void mlv_play_file(char *filename)
{
    gui_stop_menu();
    
    task_create("mlv_play_task", 0x1e, 0x4000, mlv_play_task, (void*)filename);
}

FILETYPE_HANDLER(mlv_play_filehandler)
{
    /* there is no header and clean interface yet */
    switch(cmd)
    {
        case FILEMAN_CMD_INFO:
        {
            FILE* f = FIO_OpenFile( filename, O_RDONLY | O_SYNC );
            if (!f)
            {
                return 0;
            }
            
            if(mlv_play_is_mlv(f))
            {
                strcpy(data, "A MLV v2.0 Video");
            }
            else if(mlv_play_is_raw(f))
            {
                strcpy(data, "A RAW Video");
            }
            else
            {
                strcpy(data, "Invalid RAW video format");
            }
            return 1;
        }
        
        case FILEMAN_CMD_VIEW_OUTSIDE_MENU:
        {
            mlv_play_file(filename);
            return 1;
        }
    }
    
    return 0; /* command not handled */
}

static unsigned int mlv_play_keypress_cbr(unsigned int key)
{
    if (mlv_play_rendering)
    {
        switch(key)
        {
            case MODULE_KEY_UNPRESS_SET:
            {
                return 0;
            }

            /* V10: touching the screen does nothing here (it used to leave playback: people
             * reach for the timeline's playhead) */
            case MODULE_KEY_TOUCH_1_FINGER:
            case MODULE_KEY_UNTOUCH_1_FINGER:
            case MODULE_KEY_TOUCH_2_FINGER:
            case MODULE_KEY_UNTOUCH_2_FINGER:
            {
                return 0;
            }

            case MODULE_KEY_PRESS_SET:
            case MODULE_KEY_WHEEL_UP:
            case MODULE_KEY_WHEEL_DOWN:
            case MODULE_KEY_WHEEL_LEFT:
            case MODULE_KEY_WHEEL_RIGHT:
            case MODULE_KEY_JOY_CENTER:
            case MODULE_KEY_PRESS_UP:
            case MODULE_KEY_PRESS_UP_RIGHT:
            case MODULE_KEY_PRESS_UP_LEFT:
            case MODULE_KEY_PRESS_RIGHT:
            case MODULE_KEY_PRESS_LEFT:
            case MODULE_KEY_PRESS_DOWN_RIGHT:
            case MODULE_KEY_PRESS_DOWN_LEFT:
            case MODULE_KEY_PRESS_DOWN:
            case MODULE_KEY_UNPRESS_UDLR:
            case MODULE_KEY_INFO:
            case MODULE_KEY_Q:
            case MODULE_KEY_PICSTYLE:
            case MODULE_KEY_PRESS_DP:
            case MODULE_KEY_UNPRESS_DP:
            case MODULE_KEY_RATE:
            case MODULE_KEY_TRASH:
            case MODULE_KEY_PLAY:
            case MODULE_KEY_MENU:
            case MODULE_KEY_PRESS_ZOOMIN:
            {
                msg_queue_post(mlv_play_queue_osd, (uint32_t) key);
                return 0;
            }

            /* Zero = a Canon event with no module key code (internal GUI commands, e.g. the power
             * switch while in playback).  Pass them on: swallowing them kept Canon from finishing
             * its power-off, and the camera hung on the sensor cleaning screen. */
            case 0:
            {
                return 1;
            }
            
            /* any other key aborts playback */
            default:
            {
                /*
                int loops = 0;
                while(loops < 50)
                {
                    bmp_printf(FONT_MED, 30, 400, "key 0x%02X not handled, exiting", key);
                    loops++;
                }
                */
                mlv_play_render_abort = 1;
                return 0;
            }
        }
    }
    else if(raw_video_enabled || mlv_video_enabled)
    {
        if (!is_movie_mode())
            return 1;

        if (!liveview_display_idle())
            return 1;
        
        if (RECORDING)
            return 1;
        
        switch(key)
        {
            case MODULE_KEY_PLAY:
            {
                /* Canon handles the PLAY key itself and enters playback the normal way; the
                 * player then takes over the screen.  Requesting playback mode from Live View
                 * (SetGUIRequestMode) instead cost the camera a further task slot: with the
                 * task table full (104 of 104 with the player open) the camera could not start
                 * the task its power-off needs and hung on the sensor cleaning screen. */
                mlv_play_canon_play_pending = 1;
                task_create("mlv_play_task", 0x1e, 0x4000, mlv_play_task, NULL);
                return 1;
            }
        }
        
    }
    
    return 1;
}

static unsigned int mlv_play_init()
{
    /* setup log file */
    mlv_play_trace_ctx = trace_start("mlv_play", "mlv_play.log");
    trace_set_flushrate(mlv_play_trace_ctx, 500);
    trace_format(mlv_play_trace_ctx, TRACE_FMT_TIME_REL | TRACE_FMT_COMMENT, ' ');
    
    /* setup queues for frame buffers */
    mlv_play_queue_empty = (struct msg_queue *) msg_queue_create("mlv_play_queue_empty", 10);
    mlv_play_queue_render = (struct msg_queue *) msg_queue_create("mlv_play_queue_render", 10);
    mlv_play_queue_osd = (struct msg_queue *) msg_queue_create("mlv_play_queue_osd", 10);
    mlv_play_queue_fps = (struct msg_queue *) msg_queue_create("mlv_play_queue_fps", 100);
    
    mlv_playlist_queue = (struct msg_queue *) msg_queue_create("mlv_playlist_queue", 500);
    mlv_playlist_scan_queue = (struct msg_queue *) msg_queue_create("mlv_playlist_scan_queue", 500);
    
    fileman_register_type("RAW", "RAW Video", mlv_play_filehandler);
    fileman_register_type("MLV", "MLV Video", mlv_play_filehandler);
    
    mlv_play_sem = create_named_semaphore("mlv_play_running", 1);

    return 0;
}

static unsigned int mlv_play_deinit()
{
    return 0;
}

MODULE_INFO_START()
    MODULE_INIT(mlv_play_init)
    MODULE_DEINIT(mlv_play_deinit)
MODULE_INFO_END()

MODULE_CBRS_START()
    MODULE_CBR(CBR_KEYPRESS, mlv_play_keypress_cbr, 0)
MODULE_CBRS_END()

MODULE_PROPHANDLERS_START()
MODULE_PROPHANDLERS_END()

MODULE_CONFIGS_START()
    MODULE_CONFIG(mlv_play_quality)
    MODULE_CONFIG(mlv_play_exact_fps)
MODULE_CONFIGS_END()
