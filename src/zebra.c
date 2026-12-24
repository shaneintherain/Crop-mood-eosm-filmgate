/** \file
 * Big file that needs to be splitted by features
 *
 */
/*
 * Copyright (C) 2009 Trammell Hudson <hudson+ml@osresearch.net>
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

#include "zebra.h"
#include "vectorscope.h"
#include "electronic_level.h"
#include "dryos.h"
#include "bmp.h"
#include "version.h"
#include "config.h"
#include "menu.h"
#include "property.h"
#include "gui.h"
#include "lens.h"
#include "math.h"
#include "beep.h"
#include "raw.h"
#include "shoot.h"
#include "focus.h"
#include "lvinfo.h"
#include "powersave.h"
#include "menu-grid.h"

#ifdef CONFIG_SLIM_MENUS
#include "module.h"

/* Keep zebra drawing out of the bitmap layer while Dual ISO is recording.
 * Dual ISO owns the alternating-row preview at that point; its zebra pass
 * adds work and makes the striped preview harder to judge. */
static int (*dual_iso_is_enabled)() = MODULE_FUNCTION(dual_iso_is_enabled);

static int slim_hide_zebras_during_dual_iso_recording(void)
{
    return RECORDING && dual_iso_is_enabled && dual_iso_is_enabled();
}
#endif

#include "imgconv.h"
#include "falsecolor.h"
#include "histogram.h"

#ifdef CONFIG_SLIM_MENUS
extern int lut_preview;
extern void lut_preview_toggle(void *priv, int delta);
extern MENU_UPDATE_FUNC(lut_preview_menu_update);
extern int lut_preview_worker_needed(void);
#endif

/* todo: move battery stuff in battery.c */
#include "battery.h"

#ifdef FEATURE_LCD_SENSOR_SHORTCUTS
#include "lcdsensor.h"
#endif

#if defined(FEATURE_RAW_HISTOGRAM) || defined(FEATURE_RAW_ZEBRAS) || defined(FEATURE_RAW_SPOTMETER)
#define FEATURE_RAW_OVERLAYS
#endif


#define DIGIC_ZEBRA_REGISTER 0xC0F140cc

// those colors will not be considered for histogram (so they should be very unlikely to appear in real situations)
#define MZ_WHITE 0xFE12FE34
#define MZ_BLACK 0x00120034
#define MZ_GREEN 0xB68DB69E

// spotmeter_formula modes
#define SPTMTR_F_RGB_PERCENT 4

/* Graph touch handling needs the common overlay cleanup path before its
 * definition later in this file. */
void redraw(void);

#ifdef CONFIG_KILL_FLICKER // this will block all Canon drawing routines when the camera is idle 
extern int kill_canon_gui_mode;
#endif                      // but it will display ML graphics




static void waveform_init();
//~ static void histo_init();
static void do_disp_mode_change();
static void show_overlay();
static void transparent_overlay_from_play();
static void transparent_overlay_offset_clear(void* priv, int delta);
//~ static void draw_histogram_and_waveform();
static void schedule_transparent_overlay();
//~ static void defish_draw();
//~ static void defish_draw_lv_color();
static int zebra_color_word_row(int c, int y);
static void spotmeter_step();
static int zebra_rgb_color(int underexposed, int clipR, int clipG, int clipB, int y);
static int zebra_rgb_solid_color(int underexposed, int clipR, int clipG, int clipB);

//~ static void defish_draw_play();

extern void zoom_sharpen_step();
extern void bv_auto_update();

void lens_display_set_dirty();
void update_disp_mode_bits_from_params();
//~ void uyvy2yrgb(uint32_t , int* , int* , int* , int* );
int toggle_disp_mode();
static void toggle_disp_mode_menu(void *priv, int delta);

// in movie mode: skip the 16:9 bar when computing overlays
// in photo mode: compute the overlays on full-screen image
int FAST get_y_skip_offset_for_overlays()
{
    // in playback mode, and skip 16:9 bars for movies, but cover the entire area for photos
    if (!lv) return is_pure_play_movie_mode() ? os.off_169 : 0;

    // in liveview, try not to overlap top and bottom bars
    int off = 0;
    if (lv && is_movie_mode() && video_mode_resolution <= 1) off = os.off_169;
    int t = get_ml_topbar_pos();
    int b = get_ml_bottombar_pos();
    int mid = os.y0 + (os.y_ex >> 1);
    if (t < mid && t + 25 > os.y0 + off) off = t + 25 - os.x0;
    if (t > mid) b = MIN(b, t);
    if (b < os.y_max - off) off = os.y_max - b;
    return off;
}

int FAST get_y_skip_offset_for_histogram()
{
    // in playback mode, and skip 16:9 bars for movies, but cover the entire area for photos
    if (!lv) return is_pure_play_movie_mode() ? os.off_169 : 0;

    // in liveview, try not to overlap top and bottom bars
    int off = 0;
    if (lv && is_movie_mode() && video_mode_resolution <= 1) off = os.off_169;
    return off;
}

static int is_zoom_mode_so_no_zebras() 
{ 
    if (!lv) return 0;
    if (lv_dispsize == 1) return 0;     /* always on in x1 */
    if (lv_dispsize > 5) return 1;      /* always disable in x10 zoom and also in the special x1 mode from some recent models (0x81) */
    if (raw_lv_is_enabled()) return 0;  /* exception: in raw mode we can record crop videos */
    
    return 1;
}

// true if LV image reflects accurate luma of the final picture / video
int lv_luma_is_accurate()
{
    if (is_movie_mode()) return 1;
    
    int digic_iso_gain_photo = get_digic_iso_gain_photo();
    return get_expsim() && digic_iso_gain_photo == 1024;
}

#ifdef FEATURE_SHOW_OVERLAY_FPS
static int show_lv_fps = 0; // for debugging
#endif

#define WAVEFORM_WIDTH 180
#define WAVEFORM_HEIGHT 120
#define WAVEFORM_FACTOR (1 << waveform_size) // 1, 2 or 4
#define WAVEFORM_OFFSET (waveform_size <= 1 ? 80 : 0)

#define WAVEFORM_FULLSCREEN (monitoring_enabled(waveform_draw) && waveform_size == 2)

CONFIG_INT("lv.disp.profiles", disp_profiles_0, 0);

static CONFIG_INT("disp.mode", disp_mode, 0);
static CONFIG_INT("disp.mode.a", disp_mode_a, 1);
static CONFIG_INT("disp.mode.b", disp_mode_b, 1);
static CONFIG_INT("disp.mode.c", disp_mode_c, 1);
static CONFIG_INT("disp.mode.x", disp_mode_x, 1);

#ifdef CONFIG_SLIM_MENUS
static int transparent_overlay = 0;     /* V10: Image Overlay is hidden in Slim: always OFF (a saved ON is ignored) */
#else
static CONFIG_INT( "transparent.overlay", transparent_overlay, 0);
#endif
static CONFIG_INT( "transparent.overlay.x", transparent_overlay_offx, 0);
static CONFIG_INT( "transparent.overlay.y", transparent_overlay_offy, 0);
static CONFIG_INT( "transparent.overlay.autoupd", transparent_overlay_auto_update, 0);
static int transparent_overlay_hidden = 0;

static CONFIG_INT( "global.draw",   global_draw, 3 );

#define ZEBRAS_IN_QUICKREVIEW (global_draw > 1)
#define ZEBRAS_IN_LIVEVIEW (global_draw & 1)

static CONFIG_INT( "zebra.draw",    zebra_draw, 0 );
#ifdef FEATURE_ZEBRA_FAST
static CONFIG_INT( "zebra.colorspace",    zebra_colorspace,   2 );// luma/rgb/lumafast
#else
static CONFIG_INT( "zebra.colorspace",    zebra_colorspace,   0 );// luma/rgb/lumafast
#endif
static CONFIG_INT( "zebra.thr.hi",    zebra_level_hi, 99 );
static CONFIG_INT( "zebra.thr.lo",    zebra_level_lo, 0 );
static CONFIG_INT( "zebra.rec", zebra_rec,  1 );
#ifdef CONFIG_SLIM_MENUS
static CONFIG_INT( "zebra.raw.under", zebra_raw_underexposure,  0 );
#define ZEBRA_MODE_OVER       MONITOR_PERFORMANCE
#define ZEBRA_MODE_OVER_UNDER 2
#define ZEBRA_MODE_MAX        ZEBRA_MODE_OVER_UNDER
#else
static CONFIG_INT( "zebra.raw.under", zebra_raw_underexposure,  1 );
#endif

#define MZ_ZOOM_WHILE_RECORDING 1
#define MZ_ZOOMREC_N_FOCUS_RING 2
#define MZ_TAKEOVER_ZOOM_IN_BTN 3
#define MZ_ALWAYS_ON            4
static CONFIG_INT( "zoom.overlay", zoom_overlay_enabled, 0);
static CONFIG_INT( "zoom.overlay.trig", zoom_overlay_trigger_mode, MZ_TAKEOVER_ZOOM_IN_BTN);
static CONFIG_INT( "zoom.overlay.size", zoom_overlay_size, 1);
static CONFIG_INT( "zoom.overlay.x", zoom_overlay_x, 1);
static CONFIG_INT( "zoom.overlay.pos", zoom_overlay_pos, 1);
static CONFIG_INT( "zoom.overlay.split", zoom_overlay_split, 0);

int get_zoom_overlay_trigger_mode() 
{ 
#ifdef FEATURE_MAGIC_ZOOM
    if (!get_global_draw()) return 0;
    if (!zoom_overlay_enabled) return 0;
    return zoom_overlay_trigger_mode;
#else
    return 0;
#endif
}

int get_zoom_overlay_trigger_by_focus_ring()
{
#ifdef FEATURE_MAGIC_ZOOM
    int z = get_zoom_overlay_trigger_mode();
    #ifdef CONFIG_ZOOM_BTN_NOT_WORKING_WHILE_RECORDING
    return z == 2 || z == 3;
#else
    return z == 2;
    #endif
#else
    return 0;
#endif
}

static int get_zoom_overlay_trigger_by_halfshutter()
{
#ifdef FEATURE_MAGIC_ZOOM
    #ifdef CONFIG_ZOOM_BTN_NOT_WORKING_WHILE_RECORDING
    int z = get_zoom_overlay_trigger_mode();
    return z == 1 || z == 3;
#else
    return 0;
    #endif
#else
    return 0;
#endif
}

static int zoom_overlay_triggered_by_zoom_btn = 0;
static int zoom_overlay_triggered_by_focus_ring_countdown = 0;
static int is_zoom_overlay_triggered_by_zoom_btn() 
{ 
    if (!get_global_draw()) return 0;
    return zoom_overlay_triggered_by_zoom_btn;
}

static int zoom_overlay_dirty = 0;

int should_draw_zoom_overlay()
{
#ifdef FEATURE_MAGIC_ZOOM
    if (!lv) return 0;
    if (!zoom_overlay_enabled) return 0;
    if (!zebra_should_run()) return 0;
    if (EXT_MONITOR_RCA) return 0;
    if (hdmi_code >= 5) return 0;
    #if defined(CONFIG_DISPLAY_FILTERS) && defined(CONFIG_CAN_REDIRECT_DISPLAY_BUFFER) && !defined(CONFIG_CAN_REDIRECT_DISPLAY_BUFFER_EASILY)
    extern int display_broken_for_mz(); /* tweaks.c */
    if (display_broken_for_mz()) return 0;
    #endif
    
    if (zoom_overlay_size == 3 && video_mode_crop && is_movie_mode()) return 0;
    
    if (zoom_overlay_trigger_mode == 4) return true;

    #ifdef CONFIG_ZOOM_BTN_NOT_WORKING_WHILE_RECORDING
    if (zoom_overlay_triggered_by_zoom_btn || zoom_overlay_triggered_by_focus_ring_countdown) return true;
#else
    int zt = zoom_overlay_triggered_by_zoom_btn;
    int zm = get_zoom_overlay_trigger_mode();
    if (zt && (zm==1 || zm==2) && NOT_RECORDING) zt = 0; // in ZR and ZR+F modes, if triggered while recording, it should only work while recording
    if (zt || zoom_overlay_triggered_by_focus_ring_countdown) return true;
    #endif
#endif
    return false;
}

int digic_zoom_overlay_enabled()
{
    #ifdef FEATURE_MAGIC_ZOOM_FULL_SCREEN
    return zoom_overlay_size == 3 &&
        should_draw_zoom_overlay();
#else
    return 0;
    #endif
}

int nondigic_zoom_overlay_enabled()
{
    return zoom_overlay_size != 3 &&
        should_draw_zoom_overlay();
}

static CONFIG_INT( "focus.peaking", focus_peaking, 0);
//~ static CONFIG_INT( "focus.peaking.method", focus_peaking_method, 1);
#ifdef CONFIG_SLIM_MENUS
/* Keep Danne's focus-peaking detector with a practical Slim default:
 * Balanced detection, a 0.5% target density and red dots. Slim-specific
 * config keys prevent obsolete hidden tuning from overriding these defaults
 * after an upgrade. */
static CONFIG_INT( "focus.peaking.slim.filter.edges", focus_peaking_filter_edges, 1);
static CONFIG_INT( "focus.peaking.slim.thr", focus_peaking_pthr, 5);
static CONFIG_INT( "focus.peaking.slim.color", focus_peaking_color, 0);
extern int preview_peaking;
static CONFIG_INT("focus.assist.mode2", focus_assist_mode, 0);  /* new key: old numbering had Focus Peaking at 1 */

enum slim_focus_assist_mode
{
    FOCUS_ASSIST_OFF = 0,
    FOCUS_ASSIST_SHARPER_IMAGE,
    FOCUS_ASSIST_EDGE_DETECT,
    FOCUS_ASSIST_BOXES,         /* V10 Boxes (Tripod): each cell judged against its own recent sharpest (focus pulls);
                                 * was White Boxes */
    FOCUS_ASSIST_BOXES_II,      /* V10 Boxes (Handheld): near the frame's sharpest, spread over the subject; was
                                 * Green Boxes (and before that Blue, and Boxes II) */
    FOCUS_ASSIST_FACE,          /* V10 Face Focus: a frame on the face, marks on the eyes, a meter of how sharp the
                                 * eyes are against their own recent best; green when they are at it */
};
#define FOCUS_ASSIST_LAST FOCUS_ASSIST_FACE
static int focus_boxes = 0;
static int fb_color = COLOR_WHITE;  /* V10: always white (Green Boxes removed) */

static int focus_boxes_mode_of(int mode)
{
    return mode == FOCUS_ASSIST_BOXES || mode == FOCUS_ASSIST_BOXES_II || mode == FOCUS_ASSIST_FACE;
}

static int fb_color_of(int mode)
{
    (void) mode;
    return COLOR_WHITE;
}

/* Keep the menu's plain-language order independent from the original DIGIC
 * register values. The dot-overlay Focus Peaking was removed (not useful);
 * Sharper Image and Edge Detect use the DIGIC display filter. */
static void slim_focus_assist_apply_mode(void)
{
    if (focus_assist_mode < FOCUS_ASSIST_OFF ||
        focus_assist_mode > FOCUS_ASSIST_LAST)
        focus_assist_mode = FOCUS_ASSIST_OFF;
    focus_boxes = focus_boxes_mode_of(focus_assist_mode);
    fb_color = fb_color_of(focus_assist_mode);

    /* The dot overlay is never enabled in slim builds. */
    focus_peaking = 0;
    preview_peaking =
        focus_assist_mode == FOCUS_ASSIST_SHARPER_IMAGE ? 1 :
        focus_assist_mode == FOCUS_ASSIST_EDGE_DETECT ? 2 : 0;

}

static MENU_SELECT_FUNC(slim_focus_assist_select)
{
    int *value = priv;
    if (!value) return;

    /* the menu order (the saved numbers stay as they were, so no setting changes meaning):
     * OFF, Boxes (Tripod), Boxes (Handheld), Face Focus, Sharper Image, Edge Detect (the two LCD-only
     * filters last) */
    static const int order[] = { FOCUS_ASSIST_OFF, FOCUS_ASSIST_BOXES, FOCUS_ASSIST_BOXES_II, FOCUS_ASSIST_FACE,
                                 FOCUS_ASSIST_SHARPER_IMAGE, FOCUS_ASSIST_EDGE_DETECT };
    int n = COUNT(order), pos = 0;
    for (int k = 0; k < n; k++)
        if (order[k] == *value) pos = k;
    pos = MOD(pos + (delta < 0 ? -1 : 1), n);
    *value = focus_assist_mode = order[pos];
    slim_focus_assist_apply_mode();
}
#else
static CONFIG_INT( "focus.peaking.filter.edges", focus_peaking_filter_edges, 0); // prefer texture details rather than strong edges
static CONFIG_INT( "focus.peaking.thr", focus_peaking_pthr, 5); // 1%
static CONFIG_INT( "focus.peaking.color", focus_peaking_color, 7); // R,G,B,C,M,Y,cc1,cc2
#endif
CONFIG_INT( "focus.peaking.grayscale", focus_peaking_grayscale, 0); // R,G,B,C,M,Y,cc1,cc2

#if defined(CONFIG_DISPLAY_FILTERS) && defined(FEATURE_FOCUS_PEAK_DISP_FILTER)
static CONFIG_INT( "focus.peaking.disp", focus_peaking_disp, 0); // display as dots or blended
#else
#define focus_peaking_disp 0
#endif

int focus_peaking_as_display_filter() 
{
    #if defined(CONFIG_DISPLAY_FILTERS) && defined(FEATURE_FOCUS_PEAK_DISP_FILTER)
    return lv && focus_peaking && focus_peaking_disp;
#else
    return 0;
    #endif
}

CONFIG_INT( "waveform.draw", waveform_draw,
#ifdef CONFIG_4_3_SCREEN
1
#else
0
#endif
 );
static CONFIG_INT( "waveform.size", waveform_size,  0 );
static CONFIG_INT( "waveform.bg",   waveform_bg,    COLOR_ALMOST_BLACK ); // solid black

int histogram_or_small_waveform_enabled()
{
    return 
    (
        #ifdef FEATURE_HISTOGRAM
        (
            (monitoring_enabled(hist_draw)) &&
            #ifdef FEATURE_RAW_OVERLAYS
            !(RAW_HISTOBAR_ENABLED && can_use_raw_overlays_menu()) &&
            #endif
            1
        )
        ||
        #endif
        (monitoring_enabled(waveform_draw) && !waveform_size)
    )
    && get_expsim(); 
}

       CONFIG_INT( "clear.preview", clearscreen, 0);
static CONFIG_INT( "clear.preview.delay", clearscreen_delay, 1000); // ms
       //~ CONFIG_INT( "clear.preview.mode", clearscreen_mode, 0); // 2 is always

// keep old program logic
//~ #define clearscreen (clearscreen_enabled ? clearscreen_mode+1 : 0)

static CONFIG_INT( "spotmeter.size",        spotmeter_size, 5 );
static CONFIG_INT( "spotmeter.draw",        spotmeter_draw, 0 );
static CONFIG_INT( "spotmeter.formula",     spotmeter_formula, 0 ); // 0 percent, 1 IRE AJ, 2 IRE Piers
static CONFIG_INT( "spotmeter.position",        spotmeter_position, 1 ); // fixed / attached to AF frame

//~ static CONFIG_INT( "unified.loop", unified_loop, 2); // temporary; on/off/auto
//~ static CONFIG_INT( "zebra.density", zebra_density, 0); 
//~ static CONFIG_INT( "hd.vram", use_hd_vram, 0); 

/**
 * Normal BMP VRAM has its origin in 720x480 center crop
 * But on HDMI you are allowed to go back 120x30 pixels (BMP_W_MINUS x BMP_H_MINUS).
 * 
 * For mirror VRAM we'll keep the same addressing mode:
 * allocate full size (960x540) and use the pointer to 720x480 center crop.
 */


static uint8_t* bvram_mirror_start = 0;
static uint8_t* bvram_mirror = 0;
uint8_t* get_bvram_mirror() { return bvram_mirror; }
//~ #define bvram_mirror bmp_vram_idle()

void monitoring_graph_clear_region(int x, int y, int w, int h)
{
    x = COERCE(x, BMP_W_MINUS, BMP_W_PLUS - 1);
    y = COERCE(y, BMP_H_MINUS, BMP_H_PLUS - 1);
    w = COERCE(w, 0, BMP_W_PLUS - x - 1);
    h = COERCE(h, 0, BMP_H_PLUS - y - 1);

    BMP_LOCK(
        /* Clear both copies. Clearing only the visible buffer lets a later
         * mirror refresh restore the old 2x graph as a black rectangle. */
        bmp_fill(0, x, y, w, h);
        if (bvram_mirror)
        {
            for (int row = y; row < y + h; row++)
                memset(bvram_mirror + BM(x, row), 0, w);
        }
    )
}

#include "cropmarks.h"   /* FILM_LINE_W */
#include "cropmarks.c"

PROP_HANDLER(PROP_HOUTPUT_TYPE)
{
    extern int ml_started;
    if (ml_started) redraw();
}

#ifdef CONFIG_VARIANGLE_DISPLAY
static volatile int lcd_position = 0;
static volatile int display_dont_mirror_dirty;
PROP_HANDLER(PROP_LCD_POSITION)
{
    if (lcd_position != (int)buf[0]) display_dont_mirror_dirty = 1;
    lcd_position = buf[0];
    redraw_after(100);
}
#endif

/* from powersave.c */
extern int idle_globaldraw_disable;

int get_global_draw() // menu setting, or off if 
{
#ifdef FEATURE_GLOBAL_DRAW
    
    #ifdef LV_DISP_MODE
        lv_disp_mode = LV_DISP_MODE;
    #endif

    extern int ml_started;
    if (!ml_started) return 0;
    if (!global_draw) return 0;
    
    if (PLAY_MODE) return 1; // exception, always draw stuff in play mode
    
    #ifdef CONFIG_CONSOLE
    extern int console_visible;
    if (console_visible && !lv) return 0;
    #endif
    
    if (lv && ZEBRAS_IN_LIVEVIEW)
    {
        return 
            lv_disp_mode == 0 &&
            !idle_globaldraw_disable && 
            bmp_is_on() &&
            DISPLAY_IS_ON && 
            !RECORDING_H264_STARTING &&
            #ifdef CONFIG_KILL_FLICKER
            !(lv && kill_canon_gui_mode && !canon_gui_front_buffer_disabled() && !gui_menu_shown()) &&
            #endif
            !LV_PAUSED && 
            job_state_ready_to_take_pic();
    }
    
    if (!lv && ZEBRAS_IN_QUICKREVIEW)
    {
        return DISPLAY_IS_ON;
    }
#endif
    return 0;
}

int get_global_draw_setting() // whatever is set in menu
{
    return global_draw;
}

/** Store the waveform data for each of the WAVEFORM_WIDTH bins with
 * 128 levels
 */
static uint8_t* waveform = 0;
#define WAVEFORM_UNSAFE(x,y) (waveform[(x) + (y) * WAVEFORM_WIDTH])
#define WAVEFORM(x,y) (waveform[COERCE((x), 0, WAVEFORM_WIDTH-1) + COERCE((y), 0, WAVEFORM_HEIGHT-1) * WAVEFORM_WIDTH])
static int waveform_touch_expanded;
static int waveform_touch_x, waveform_touch_y, waveform_touch_w, waveform_touch_h;
#ifdef CONFIG_SLIM_MENUS
static void waveform_touch_tap(void);
/* Waveform corner (0 bottom right, 1 top right, 2 top left, 3 bottom left). */
static CONFIG_INT( "waveform.corner", wf_corner, 3 );
static MENU_SELECT_FUNC(hist_slim_select);
static MENU_SELECT_FUNC(wf_slim_select);
/* Large waveform (a single tap on the waveform, or INFO): twice the size in its corner, like the
 * histogram's Large.  (The V10 full-screen waveform was removed.) */
static int wf_full;
#endif
#define WF_FULL_ACTIVE 0
static uint32_t waveform_clip_r, waveform_clip_g, waveform_clip_b, waveform_clip_total;

/* After a graph resize, the cleared area can hold part of the white video frame (crop marks),
 * and the clear also wipes the saved copy of them: mark the saved copy invalid and rebuild the
 * frame right now (fast, it only redraws the crop marks - never the generic redraw, which
 * temporarily exposes Canon).  If that cannot run right now (menu open etc.), the normal
 * crop mark poll does it a moment later. */
static void monitoring_graph_restore_frame(void)
{
    cropmark_cache_dirty = 1;
    crop_set_dirty(2);      /* fallback; the redraw below resets it when it runs */
    cropmark_redraw();
}

int monitoring_graph_touch_toggle(int x, int y)
{
#ifdef CONFIG_SLIM_MENUS
    if (WF_FULL_ACTIVE)
    {
        if (x < waveform_touch_x || x >= waveform_touch_x + waveform_touch_w ||
            y < waveform_touch_y || y >= waveform_touch_y + waveform_touch_h)
            return 0;
        waveform_touch_tap();
        return 1;
    }
#endif
    if (histogram_touch_toggle_at(x, y))
    {
#ifdef CONFIG_SLIM_MENUS
        /* Slim: the tap is only recorded; the overlay task resizes/moves the
         * graph and repaints the film frame exactly where it used to be. */
#else
        /* histogram_touch_toggle_at already clears the previous footprint.
         * The normal overlay task will draw the new size without asking Canon
         * to redraw its dialog/front buffer.  The cleared area can also hold part of
         * the white video frame (crop marks), and that clear also wipes the saved copy of
         * the crop marks: mark the saved copy invalid so they are rebuilt, not just re-copied. */
        monitoring_graph_restore_frame();
#endif
        return 1;
    }

    if (!monitoring_enabled(waveform_draw) ||
        x < waveform_touch_x || x >= waveform_touch_x + waveform_touch_w ||
        y < waveform_touch_y || y >= waveform_touch_y + waveform_touch_h)
        return 0;

#ifdef CONFIG_SLIM_MENUS
    /* Slim: only record the tap; the overlay task resizes/moves the graph
     * and repaints the film frame exactly where it used to be. */
    waveform_touch_tap();
#else
    /* Like the histogram, remove every pixel of the old graph, including
     * the external clipping-dot lane, before switching its scale. */
    monitoring_graph_clear_region(waveform_touch_x - 1,
                                  waveform_touch_y - 1,
                                  waveform_touch_w + 20,
                                  waveform_touch_h + 2);
    waveform_touch_expanded = !waveform_touch_expanded;
    /* The normal overlay task redraws this at its next monitoring refresh.
     * Never call the generic redraw path here: it temporarily exposes Canon.
     * The cleared area can hold part of the white video frame, and the clear also wipes the
     * saved copy of the crop marks: invalidate it so they are rebuilt. */
    monitoring_graph_restore_frame();
#endif
    return 1;
}

/** Generate the histogram data from the YUV frame buffer.
 *
 * Walk the frame buffer two pixels at a time, in 32-bit chunks,
 * to avoid err70 while recording.
 *
 * Average two adjacent pixels to try to reduce noise slightly.
 *
 * Update the hist_max for the largest number of bin entries found
 * to scale the histogram to fit the display box from top to
 * bottom.
 */

#if defined(FEATURE_HISTOGRAM) || defined(FEATURE_WAVEFORM) || defined(FEATURE_VECTORSCOPE)
#ifdef FEATURE_HISTOGRAM
static void hist_add_pixel(uint32_t pixel, int Y)
{
    if (histogram.is_rgb)
    {
        int R, G, B;
        //~ uyvy2yrgb(pixel, &Y, &R, &G, &B);
        COMPUTE_UYVY2YRGB(pixel, Y, R, G, B);
        // YRGB range: 0-255
        uint32_t R_level = (R * HIST_WIDTH) >> 8;
        uint32_t G_level = (G * HIST_WIDTH) >> 8;
        uint32_t B_level = (B * HIST_WIDTH) >> 8;
        
        histogram.hist_r[R_level & (HIST_WIDTH-1)]++;
        histogram.hist_g[G_level & (HIST_WIDTH-1)]++;
        histogram.hist_b[B_level & (HIST_WIDTH-1)]++;
    }
    
    /* luma component is always computed, since we need histogram.max */
    /* and it's much less expensive than RGB anyway */
    histogram.total_px++;
    uint32_t hist_level = (Y * HIST_WIDTH) >> 8;

    // Ignore the 0 bin.  It generates too much noise
    unsigned count = ++ (histogram.hist[ hist_level & (HIST_WIDTH-1)]);
    if( hist_level && count > histogram.max )
        histogram.max = count;
}
#endif

#ifdef FEATURE_WAVEFORM
static inline void waveform_add_pixel(int x, int Y)
{
    if (!waveform) return;
    uint8_t* w = &WAVEFORM(((x-os.x0) * WAVEFORM_WIDTH) / os.x_ex, (Y * WAVEFORM_HEIGHT) >> 8);
    if ((*w) < 250) (*w)++;
}

static inline void waveform_add_clip_pixel(uint32_t pixel)
{
    int Y, R, G, B;
    COMPUTE_UYVY2YRGB(pixel, Y, R, G, B);
    waveform_clip_total++;
    if (R >= 254) waveform_clip_r++;
    if (G >= 254) waveform_clip_g++;
    if (B >= 254) waveform_clip_b++;
}

#if defined(CONFIG_SLIM_MENUS)
static int slim_wf_from_raw_scan = 0;
static int wf_scan_seq = 0;         /* counts finished raw scans, for the waveform's persistence */

void waveform_slim_scan_begin(void)
{
    slim_wf_from_raw_scan = 0;
    if (!monitoring_enabled(waveform_draw) || !can_use_raw_overlays()) return;
    waveform_init();
    slim_wf_from_raw_scan = 1;
    wf_scan_seq++;
}

/* Screen columns (inclusive) the waveform's width stands for: the part of
 * the picture with RAW data, inside the film frame. */
static int slim_wf_lo, slim_wf_hi = -1;

void waveform_slim_scan_range(int lo, int hi)
{
    int x1, y1, x2, y2;
    if (film_canvas_current_rect(&x1, &y1, &x2, &y2) && x2 > x1)
    {
        lo = MAX(lo, x1);
        hi = MIN(hi, x2);
    }
    if (hi <= lo)
    {
        lo = os.x0;
        hi = os.x_max - 1;
    }
    slim_wf_lo = lo;
    slim_wf_hi = hi;
}

void waveform_slim_scan_pixel(int bmp_j, int ev_bin, int r_clip, int g_clip, int b_clip)
{
    if (!slim_wf_from_raw_scan || !waveform) return;
    if (slim_wf_hi > slim_wf_lo && (bmp_j < slim_wf_lo || bmp_j > slim_wf_hi)) return;
    int Y = (ev_bin * 255 + (HIST_WIDTH-1)/2) / (HIST_WIDTH-1);
    int bin_x = slim_wf_hi > slim_wf_lo
        ? COERCE(((bmp_j - slim_wf_lo) * WAVEFORM_WIDTH) / (slim_wf_hi - slim_wf_lo + 1), 0, WAVEFORM_WIDTH-1)
        : COERCE(((bmp_j - os.x0) * WAVEFORM_WIDTH) / os.x_ex, 0, WAVEFORM_WIDTH-1);
    int bin_y = COERCE((Y * WAVEFORM_HEIGHT) >> 8, 0, WAVEFORM_HEIGHT-1);
    uint8_t* w = &waveform[bin_x + bin_y * WAVEFORM_WIDTH];
    if ((*w) < 250) (*w)++;
    waveform_clip_total++;
    if (r_clip) waveform_clip_r++;
    if (g_clip) waveform_clip_g++;
    if (b_clip) waveform_clip_b++;
}

int waveform_slim_using_raw_scan(void)
{
    return slim_wf_from_raw_scan;
}
#endif
#endif

static void
hist_build()
{
    struct vram_info * lv = get_yuv422_vram();
    uint32_t* buf = (uint32_t*)lv->vram;
    if (!buf) return;

    int x,y;

    #ifdef FEATURE_HISTOGRAM
    memset(&histogram, 0, sizeof(histogram));
    #endif

    #ifdef FEATURE_WAVEFORM
#if defined(CONFIG_SLIM_MENUS)
    if (monitoring_enabled(waveform_draw) && !can_use_raw_overlays())
        waveform_init();
#else
    if (monitoring_enabled(waveform_draw))
        waveform_init();
    #endif
    #endif
    
    #ifdef FEATURE_VECTORSCOPE
    int vectorscope_draw = vectorscope_should_draw();
    
    if (vectorscope_draw)
    {
        vectorscope_start();
    }
    #endif
    
    #ifdef FEATURE_RAW_HISTOGRAM
    if (RAW_HISTOGRAM_ENABLED && can_use_raw_overlays())
    {
        hist_build_raw();
    }
#if defined(CONFIG_SLIM_MENUS) && defined(FEATURE_WAVEFORM)
    else if (monitoring_enabled(waveform_draw) && can_use_raw_overlays())
    {
        waveform_build_raw_slim();
    }
#endif
    #endif

#ifdef CONFIG_SLIM_MENUS
#ifdef FEATURE_WAVEFORM
    int waveform_from_raw = waveform_slim_using_raw_scan();
#else
    int waveform_from_raw = 0;
#endif
#else
    int waveform_from_raw = 0;
#endif
    
    histogram.is_rgb =
#ifdef CONFIG_SLIM_MENUS
        0;
#else
        histogram.is_raw ||    /* RAW histogram is always RGB-based */
        ((hist_type == 1 ||    /* Use YUV RGB histogram if selected */
          hist_type == 2) &&   /* Fall back to YUV RGB if we can't use the RAW RGB histogram */
         !EXT_MONITOR_RCA);    /* However, we cannot use YUV RGB histogram on RCA monitors, because they use YUV411 instead of YUV422 */
#endif
    
    if (0
        #ifdef FEATURE_WAVEFORM
        || (monitoring_enabled(waveform_draw) && !waveform_from_raw)
        #endif
        #ifdef FEATURE_VECTORSCOPE
        || vectorscope_draw
        #endif
        || (monitoring_enabled(hist_draw) && !histogram.is_raw))
    {
        /* need to scan YUV buffer for histogram/waveform/vectorscope */
    }
    else
    {
        /* optimization: no YUV-based histogram/waveform/scope enabled
         * => no need to scan the entire image */
        return;
    }
    
    int mz = nondigic_zoom_overlay_enabled();
    int off = get_y_skip_offset_for_histogram();
    for( y = os.y0 + off; y < os.y_max - off; y += 2 )
    {
        for( x = os.x0 ; x < os.x_max ; x += 2 )
        {
            uint32_t pixel = buf[BM2LV(x,y) >> 2];

            // ignore magic zoom borders
            if (mz && (pixel == MZ_WHITE || pixel == MZ_BLACK || pixel == MZ_GREEN))
                continue;

            int Y = UYVY_GET_AVG_Y(pixel);
            
            #ifdef FEATURE_HISTOGRAM
            if (monitoring_enabled(hist_draw) && !histogram.is_raw)
            {
                hist_add_pixel(pixel, Y);
            }
            #endif
            
            #ifdef FEATURE_WAVEFORM
            if (monitoring_enabled(waveform_draw)) 
            {
                waveform_add_pixel(x, Y);
                waveform_add_clip_pixel(pixel);
            }
            #endif
            
            #ifdef FEATURE_VECTORSCOPE
            if (vectorscope_draw)
            {
                int8_t U = (pixel >>  0) & 0xFF;
                int8_t V = (pixel >> 16) & 0xFF;
                vectorscope_addpixel(Y, U, V);
            }
            #endif
        }
    }
}
#endif

#ifdef FEATURE_RAW_ZEBRAS

#define ZEBRA_COLOR_WORD_SOLID(x) ( (x) | (x)<<8 | (x)<<16 | (x)<<24 )

#ifdef CONFIG_SLIM_MENUS
/* Dedicated palette slots — never use COLOR_DARK_*_MOD (21-25); Canon draws
 * x10 focus-box arrows with those indices. */
#define ZEBRA_PAL_CLIP_RGB  26
#define ZEBRA_PAL_GREEN     27
#define ZEBRA_PAL_YELLOW    28
#define ZEBRA_PAL_CYAN      29
#define ZEBRA_PAL_MAGENTA   30
#define ZEBRA_PAL_RED       31
#define ZEBRA_PAL_BLUE      32

static void zebra_slim_palette_entry(int color, int base_color,
    int luma_scale, int chroma_scale, int opacity)
{
#ifndef CONFIG_VXWORKS
    if (!DISPLAY_IS_ON || !bmp_is_on()) return;

    int orig_palette_entry = LCD_Palette[3*base_color + 2];
    uint8_t orig_y = (orig_palette_entry >> 16) & 0xFF;
    int8_t  orig_u = (orig_palette_entry >>  8) & 0xFF;
    int8_t  orig_v = (orig_palette_entry >>  0) & 0xFF;

    int y = COERCE((int)orig_y * luma_scale / 256, 0, 255);
    int u = COERCE((int)orig_u * chroma_scale / 256, -127, 127);
    int v = COERCE((int)orig_v * chroma_scale / 256, -127, 127);

    int new_palette_entry =
        ((opacity & 0xFF) << 24) |
        ((y       & 0xFF) << 16) |
        ((u       & 0xFF) <<  8) |
        ((v       & 0xFF));

    EngDrvOut(LCD_Palette[3*color], new_palette_entry);
    EngDrvOut(LCD_Palette[3*color+0x300], new_palette_entry);
#endif
}

static void zebra_init_slim_palette(void)
{
    /* Performance keeps its existing scan rate, but all RGB clip states use
     * Precision's darker red palette so zebras have one consistent color. */
    zebra_slim_palette_entry(ZEBRA_PAL_CLIP_RGB, COLOR_RED, 210, 300, 120);
    zebra_slim_palette_entry(ZEBRA_PAL_GREEN,    COLOR_RED, 210, 300, 120);
    zebra_slim_palette_entry(ZEBRA_PAL_CYAN,     COLOR_RED, 210, 300, 120);
    zebra_slim_palette_entry(ZEBRA_PAL_YELLOW,   COLOR_RED, 210, 300, 120);
    zebra_slim_palette_entry(ZEBRA_PAL_MAGENTA,  COLOR_RED, 210, 300, 120);
    zebra_slim_palette_entry(ZEBRA_PAL_RED,      COLOR_RED, 210, 300, 120);
    /* Shadow warning retains the same opacity and sampling as highlight
     * zebras, but has a dedicated dark-blue palette entry. */
    zebra_slim_palette_entry(ZEBRA_PAL_BLUE,     COLOR_BLUE, 150, 300, 120);
}

static void zebra_init_slim_palette_precision(void)
{
    /* Darker, semi-transparent zebras — smoother look, less obstruction. */
    zebra_slim_palette_entry(ZEBRA_PAL_CLIP_RGB, COLOR_BLACK,  80, 180, 130);
    zebra_slim_palette_entry(ZEBRA_PAL_GREEN,    COLOR_GREEN2, 180, 300, 120);
    zebra_slim_palette_entry(ZEBRA_PAL_CYAN,     COLOR_CYAN,   180, 300, 120);
    zebra_slim_palette_entry(ZEBRA_PAL_YELLOW,   COLOR_YELLOW, 200, 280, 115);
    zebra_slim_palette_entry(ZEBRA_PAL_MAGENTA,  COLOR_MAGENTA,200, 280, 115);
    zebra_slim_palette_entry(ZEBRA_PAL_RED,      COLOR_RED,    210, 300, 120);
    zebra_slim_palette_entry(ZEBRA_PAL_BLUE,     COLOR_BLUE,   190, 290, 120);
}

static void zebra_init_slim_palette_for_mode(void)
{
    if (monitoring_precision(zebra_draw))
        zebra_init_slim_palette_precision();
    else
        zebra_init_slim_palette();
}
#endif

static int raw_zebra_color_at(int x, int y, int white, int underexposed);

/* Slim has one deliberate shadow-warning point: 0 EV above the measured
 * RAW noise floor.  The three Zebra menu modes select it directly, rather
 * than exposing a second threshold that could disagree with the label. */
static int raw_zebra_underexposure_threshold(void)
{
#ifdef CONFIG_SLIM_MENUS
    if (zebra_draw != ZEBRA_MODE_OVER_UNDER)
        return 0;
    return ev_to_raw(-raw_info.dynamic_range / 100.0);
#else
    return zebra_raw_underexposure ?
        ev_to_raw(- (raw_info.dynamic_range - (zebra_raw_underexposure - 1) * 100) / 100.0) : 0;
#endif
}

#ifdef CONFIG_SLIM_MENUS
static CONFIG_INT("raw.zebra", raw_zebra_enable, 1);
#else
static CONFIG_INT("raw.zebra", raw_zebra_enable, 0); /* 1 = always, 2 = photo only */
#endif
#define RAW_ZEBRA_ENABLE (raw_zebra_enable == 1 || (raw_zebra_enable == 2 && !lv))

static void FAST draw_zebras_raw()
{
    if (!DISPLAY_IS_ON) return;
    if (!PLAY_OR_QR_MODE) return;
    if (!raw_update_params()) return;
    if (!raw_overlay_calibration_ready()) return;

    uint8_t * bvram = bmp_vram();
    if (!bvram) return;

    int white = raw_info.white_level;
    int underexposed = raw_zebra_underexposure_threshold();
    
    int zoom0 = (int32_t)MEM(IMGPLAY_ZOOM_LEVEL_ADDR); /* stop when zooming in playback */

    for (int i = os.y0; i < os.y_max; i ++)
    {
        int y = BM2RAW_Y(i);

        for (int j = os.x0; j < os.x_max; j ++)
        {
            int x = BM2RAW_X(j);

#ifdef CONFIG_SLIM_MENUS
            int c = raw_zebra_color_at(x, y, white, underexposed);
#else
            /* for dual ISO: show solid zebras if both sub-images are overexposed */
            /* show semitransparent zebras if only one is overexposed */
            /* impact on normal ISOs should be minimal */
            int dark = (i + j) % 4;
            int r = dark ? raw_red_pixel_dark(x, y) : raw_red_pixel_bright(x, y);
            int g = dark ? raw_green_pixel_dark(x, y) : raw_green_pixel_bright(x, y);
            int b = dark ? raw_blue_pixel_dark(x, y) : raw_blue_pixel_bright(x, y);
            int u = raw_green_pixel_bright(x, y);

            /* define this to check if color channels are identified correctly */
            #undef RAW_ZEBRA_TEST
            
            #ifdef RAW_ZEBRA_TEST
            {
                uint32_t* lv = get_yuv422_vram()->vram;
                int R = r > raw_info.black_level+16 ? (int)(log2f((r - raw_info.black_level) / 16.0f) * 255 / 10) : 1;
                int G = g > raw_info.black_level+16 ? (int)(log2f((g - raw_info.black_level) / 16.0f) * 255 / 10) : 1;
                int B = b > raw_info.black_level+16 ? (int)(log2f((b - raw_info.black_level) / 16.0f) * 255 / 10) : 1;
                int Y =  (0.257 * R) + (0.504 * G) + (0.098 * B);
                int U = -(0.148 * R) - (0.291 * G) + (0.439 * B);
                int V =  (0.439 * R) - (0.368 * G) - (0.071 * B);
                lv[BM2LV(j,i)/4] = UYVY_PACK(U,Y,V,Y);
                continue;
            }
            #endif
            
            int c = zebra_rgb_solid_color(u <= underexposed, r > white, g > white, b > white);
#endif
            if (c)
            {
                uint8_t* bp = (uint8_t*) &bvram[BM(j,i)];
                uint8_t* mp = (uint8_t*) &bvram_mirror[BM(j,i)];

                #define BP (*bp)
                #define MP (*mp)
                if (BP != 0 && BP != MP) continue;
                if ((MP & 0x80)) continue;
                
                BP = MP = c;
                    
                #undef MP
                #undef BP
            }
        }

        if (!DISPLAY_IS_ON) break;
        if (!PLAY_OR_QR_MODE) break;
        if ((int)(int32_t)MEM(IMGPLAY_ZOOM_LEVEL_ADDR) != zoom0) break; /* stop when zooming */

    }
}

void FAST zebra_highlight_raw_advanced(struct raw_highlight_info * raw_highlight_info)
{
    if (!DISPLAY_IS_ON) return;
    if (!raw_update_params()) return;
    
    if (lv)
    {
        static int aux = INT_MIN;
        if (!should_run_polling_action(2000, &aux))
            return;
    }

    uint8_t * bvram = bmp_vram();
    if (!bvram) return;
    
    int gray_projection = raw_highlight_info->gray_projection;

    for (int i = os.y0; i < os.y_max; i ++)
    {
        int y = BM2RAW_Y(i);
        int p_prev = 0;

        for (int j = os.x0; j < os.x_max; j ++)
        {
            int x = BM2RAW_X(j);
            
            int color = 0;
            int p = raw_get_gray_pixel(x, y, gray_projection);
            for (struct raw_highlight_info * hinf = raw_highlight_info; hinf->raw_level_lo || hinf->raw_level_hi; hinf++)
            {
                /* gray projection changed? re-sample the pixel */
                if (hinf->gray_projection != gray_projection)
                {
                    gray_projection = hinf->gray_projection;
                    p = raw_get_gray_pixel(x, y, gray_projection);
                }

                /* draw line around the highlighted area? */
                if (hinf->line_type && p_prev)
                {
                    /* don't use exact checks in order to filter out some noise */
                    int sign = SGN(p - hinf->raw_level_lo);
                    int sign_prev = SGN(p_prev - hinf->raw_level_lo);
                    int zerocross = sign != sign_prev;
                    
                    if (unlikely(hinf->raw_level_hi != hinf->raw_level_lo))
                    {
                        int sign = SGN(p - hinf->raw_level_hi);
                        int sign_prev = SGN(p_prev - hinf->raw_level_hi);
                        int zerocross_hi = sign != sign_prev;
                        zerocross = zerocross || zerocross_hi;
                    }
                    
                    if (zerocross)
                    {
                        color = hinf->color;
                    }
                }
                
                /* fill the highlighted area with something? */
                if (!color && hinf->fill_type)
                {
                    int should_fill = 
                        hinf->fill_type == ZEBRA_FILL_DIAG ? (i + j) % 4 == 0 : 
                        hinf->fill_type == ZEBRA_FILL_50_PERCENT ? (i + j) % 2 :
                        1;
                    
                    if (should_fill)
                    {
                        if (p >= hinf->raw_level_lo && p <= hinf->raw_level_hi)
                        {
                            color = hinf->color;
                        }
                    }
                }

                if (color)
                {
                    /* do not check further rules if a pixel was drawn */
                    /* (first rules have higher priority) */
                    break;
                }
            }
            p_prev = p;

            /* should we draw something? */
            if (color || lv)
            {
                uint8_t* bp = (uint8_t*) &bvram[BM(j,i)];
                uint8_t* mp = (uint8_t*) &bvram_mirror[BM(j,i)];

                #define BP (*bp)
                #define MP (*mp)
                if (BP != 0 && BP != MP) continue;
                if ((MP & 0x80)) continue;
                
                BP = MP = color;
                    
                #undef MP
                #undef BP
            }
        }

        if (!DISPLAY_IS_ON) break;
   }
}

static int raw_zebra_color_at(int x, int y, int white, int underexposed)
{
    if (x < raw_info.active_area.x1 || x > raw_info.active_area.x2) return 0;
    if (y < raw_info.active_area.y1 || y > raw_info.active_area.y2) return 0;

#ifdef CONFIG_SLIM_MENUS
    if (monitoring_precision(zebra_draw))
    {
        int r = raw_red_pixel_dark(x, y);
        int g = raw_green_pixel_dark(x, y);
        int b = raw_blue_pixel_dark(x, y);
        int u = raw_green_pixel_bright(x, y);
        return zebra_rgb_solid_color(u <= underexposed, r > white, g > white, b > white);
    }

    struct raw_pixblock * const buf = (void*)raw_info.buffer;
    int ye = (y / 2) * 2;
    int i = (ye * raw_info.width + x) / 8;
    int ip = i - raw_info.width * 2 / 8;
    int ib = ((ye - 1) * raw_info.width + x) / 8;
    int ibp = ib - raw_info.width * 2 / 8;
    int r = MIN(buf[i].a, buf[ip].a);
    int g = MIN(buf[i].h, buf[ip].h);
    int b = MIN(buf[ib].h, buf[ibp].h);
    int u = MAX(buf[i].h, buf[ip].h);

    return zebra_rgb_solid_color(u <= underexposed, r > white, g > white, b > white);
#else
    int r = raw_red_pixel_dark(x, y);
    int g = raw_green_pixel_dark(x, y);
    int b = raw_blue_pixel_dark(x, y);
    int u = raw_green_pixel_bright(x, y);

    return zebra_rgb_solid_color(u <= underexposed, r > white, g > white, b > white);
#endif
}

static void FAST draw_zebras_raw_lv()
{
    static int raw_zebra_aux = INT_MIN;
    if (should_run_polling_action(1000, &raw_zebra_aux) || !raw_info.black_level)
    {
        if (!raw_update_params()) return;
    }
    else if (raw_info.bits_per_pixel != 14)
    {
        return;
    }

    if (!raw_overlay_calibration_ready())
        return;

#ifdef CONFIG_SLIM_MENUS
    static int slim_zebra_palette_aux = INT_MIN;
    if (should_run_polling_action(3000, &slim_zebra_palette_aux))
        zebra_init_slim_palette_for_mode();
#endif

    uint8_t * const bvram = bmp_vram_real();
    if (!bvram) return;
    uint8_t * const bvram_mirror = get_bvram_mirror();
    if (!bvram_mirror) return;

    int white = raw_info.white_level;
    if (white > 16383) white = 15000;
    int underexposed = raw_zebra_underexposure_threshold();

    int off = get_y_skip_offset_for_overlays();
#ifdef CONFIG_SLIM_MENUS
    int row_step = monitoring_precision(zebra_draw) ? 1 : 2;
#else
    int row_step = 2;
#endif
    for(int i = os.y0 + off; i < os.y_max - off; i += row_step )
    {
        int y = BM2RAW_Y(i);
        if (y < raw_info.active_area.y1 || y > raw_info.active_area.y2) continue;

#ifdef CONFIG_SLIM_MENUS
        if (monitoring_precision(zebra_draw))
        {
            int y2 = BM2RAW_Y(i + 1);

            uint32_t * const b_row = (uint32_t*)( bvram        + BM_R(i)   );
            uint32_t * const m_row = (uint32_t*)( bvram_mirror + BM_R(i)   );

            uint32_t* bp;
            uint32_t* mp;

            for (int j = os.x0; j < os.x_max; j += 4)
            {
                int x = BM2RAW_X(j);
                if (x < raw_info.active_area.x1 || x > raw_info.active_area.x2) continue;

                bp = b_row + (j >> 2);
                mp = m_row + (j >> 2);

                #define BP (*bp)
                #define MP (*mp)
                #define BN (*(bp + BMPPITCH/4))
                #define MN (*(mp + BMPPITCH/4))

                if (BP != 0 && BP != MP) { little_cleanup(bp, mp); continue; }
                if (BN != 0 && BN != MN) { little_cleanup(bp + (BMPPITCH >> 2), mp + (BMPPITCH >> 2)); continue; }
                if ((MP & 0x80808080) || (MN & 0x80808080)) continue;

                BP = MP = raw_zebra_color_at(x, y, white, underexposed);
                BN = MN = raw_zebra_color_at(x, y2, white, underexposed);

                #undef MN
                #undef BN
                #undef MP
                #undef BP
            }
        }
        else
        {
        /* dannephoto-style 8px row writes; alignment comes from lv2raw geometry in raw.c */
        uint64_t * const b_row = (uint64_t*)( bvram        + BM_R(i) );
        uint64_t * const m_row = (uint64_t*)( bvram_mirror + BM_R(i) );

        for (int j = os.x0; j < os.x_max; j += 8)
        {
            int x = BM2RAW_X(j);
            if (x < raw_info.active_area.x1 || x > raw_info.active_area.x2) continue;

            uint64_t* bp = b_row + (j >> 3);
            uint64_t* mp = m_row + (j >> 3);

            #define BP (*bp)
            #define MP (*mp)

            if (BP != 0 && BP != MP)
            {
                little_cleanup(bp, mp);
                little_cleanup((uint8_t*)bp + 4, (uint8_t*)mp + 4);
                continue;
            }

            int c = raw_zebra_color_at(x, y, white, underexposed);
            if (!c)
            {
                if (BP != 0) BP = MP = 0;
                continue;
            }
            if (MP & 0x8080808080808080ULL) continue;

            uint32_t c32 = (uint32_t)c;
            BP = MP = c32 | ((uint64_t)c32 << 32);

            #undef MP
            #undef BP
        }
        }
#else
        int y2 = BM2RAW_Y(i + 1);

        uint32_t * const b_row = (uint32_t*)( bvram        + BM_R(i)   );
        uint32_t * const m_row = (uint32_t*)( bvram_mirror + BM_R(i)   );

        uint32_t* bp;
        uint32_t* mp;

        for (int j = os.x0; j < os.x_max; j += 4)
        {
            int x = BM2RAW_X(j);

            bp = b_row + (j >> 2);
            mp = m_row + (j >> 2);

            #define BP (*bp)
            #define MP (*mp)
            #define BN (*(bp + BMPPITCH/4))
            #define MN (*(mp + BMPPITCH/4))

            if (BP != 0 && BP != MP) { little_cleanup(bp, mp); continue; }
            if (BN != 0 && BN != MN) { little_cleanup(bp + (BMPPITCH >> 2), mp + (BMPPITCH >> 2)); continue; }
            if ((MP & 0x80808080) || (MN & 0x80808080)) continue;

            BP = MP = raw_zebra_color_at(x, y, white, underexposed);
            BN = MN = raw_zebra_color_at(x, y2, white, underexposed);

            #undef MN
            #undef BN
            #undef MP
            #undef BP
        }
#endif
    }
}

static MENU_UPDATE_FUNC(raw_zebra_update)
{
    menu_checkdep_raw(entry, info);

    if (raw_zebra_enable)
        MENU_SET_WARNING(MENU_WARN_INFO, "Will use RAW RGB zebras %safter taking a pic.", raw_zebra_enable == 1 ? "in Live View and " : "");
}
#endif

/* used for auto bracketing */
int get_under_and_over_exposure(int thr_lo, int thr_hi, int* under, int* over)
{
    *under = -1;
    *over = -1;
    struct vram_info * lv = get_yuv422_vram();
    if (!lv) return -1;

    *under = 0;
    *over = 0;
    int total = 0;
    void* vram = lv->vram;

    bmp_draw_rect(COLOR_GRAY(50), os.x0 + 20, os.y0 + 20, os.x_ex - 40, os.y_ex - 40);
    for (int y = os.y0 + 20 ; y < os.y_max - 20; y++)
    {
        uint32_t * const v_row = (uint32_t*)( vram + BM2LV_R(y) );
        for (int x = os.x0 + 20 ; x < os.x_max - 20; x += 2)
        {
            uint32_t pixel = v_row[x >> 1];
            
            int Y, R, G, B;
            COMPUTE_UYVY2YRGB(pixel, Y, R, G, B);
            
            int M = MAX(R,G);
            M = MAX(M, B);
            if (pixel && Y < thr_lo) (*under)++; // try to ignore black bars
            if (M > thr_hi) (*over)++;
            total++;
        }
    }
    return total;
}

#ifdef FEATURE_ZEBRA
#ifndef ZEBRA_COLOR_WORD_SOLID
#define ZEBRA_COLOR_WORD_SOLID(x) ( (x) | (x)<<8 | (x)<<16 | (x)<<24 )
#endif
static int zebra_rgb_color(int underexposed, int clipR, int clipG, int clipB, int y)
{
    if (underexposed) return zebra_color_word_row(79, y);
    
    switch ((clipR ? 4 : 0) |
            (clipG ? 2 : 0) |
            (clipB ? 1 : 0))
    {
        case 0b111: return ZEBRA_COLOR_WORD_SOLID(COLOR_BLACK);
        case 0b110: return ZEBRA_COLOR_WORD_SOLID(COLOR_YELLOW);
        case 0b101: return ZEBRA_COLOR_WORD_SOLID(COLOR_MAGENTA);
        case 0b011: return ZEBRA_COLOR_WORD_SOLID(COLOR_CYAN);
        case 0b100: return y&2 ? 0 : ZEBRA_COLOR_WORD_SOLID(COLOR_RED);
        case 0b001: return y&2 ? 0 : ZEBRA_COLOR_WORD_SOLID(COLOR_BLUE);
        case 0b010: return y&2 ? 0 : ZEBRA_COLOR_WORD_SOLID(COLOR_GREEN2);
        default: return 0;
    }
}

static int zebra_rgb_solid_color(int underexposed, int clipR, int clipG, int clipB)
{
    if (underexposed)
    {
#ifdef CONFIG_SLIM_MENUS
        return ZEBRA_COLOR_WORD_SOLID(ZEBRA_PAL_BLUE);
#else
        return ZEBRA_COLOR_WORD_SOLID(79);
#endif
    }
    
    switch ((clipR ? 4 : 0) |
            (clipG ? 2 : 0) |
            (clipB ? 1 : 0))
    {
#ifdef CONFIG_SLIM_MENUS
        case 0b111: return ZEBRA_COLOR_WORD_SOLID(ZEBRA_PAL_CLIP_RGB);
        case 0b110: return ZEBRA_COLOR_WORD_SOLID(ZEBRA_PAL_YELLOW);
        case 0b101: return ZEBRA_COLOR_WORD_SOLID(ZEBRA_PAL_MAGENTA);
        case 0b011: return ZEBRA_COLOR_WORD_SOLID(ZEBRA_PAL_CYAN);
        case 0b100: return ZEBRA_COLOR_WORD_SOLID(ZEBRA_PAL_RED);
        case 0b001: return ZEBRA_COLOR_WORD_SOLID(ZEBRA_PAL_BLUE);
        case 0b010: return ZEBRA_COLOR_WORD_SOLID(ZEBRA_PAL_GREEN);
#else
        case 0b111: return ZEBRA_COLOR_WORD_SOLID(COLOR_BLACK);
        case 0b110: return ZEBRA_COLOR_WORD_SOLID(COLOR_YELLOW);
        case 0b101: return ZEBRA_COLOR_WORD_SOLID(COLOR_MAGENTA);
        case 0b011: return ZEBRA_COLOR_WORD_SOLID(COLOR_CYAN);
        case 0b100: return ZEBRA_COLOR_WORD_SOLID(COLOR_RED);
        case 0b001: return ZEBRA_COLOR_WORD_SOLID(COLOR_BLUE);
        case 0b010: return ZEBRA_COLOR_WORD_SOLID(COLOR_GREEN2);
#endif
        default: return 0;
    }
}
#endif

#ifdef FEATURE_WAVEFORM
static void waveform_draw_clip_points(unsigned x_origin, unsigned y_origin,
                                      unsigned width, unsigned height,
                                      unsigned scale)
{
    uint32_t threshold = MAX(waveform_clip_total / 100000, 1);
#ifdef CONFIG_SLIM_MENUS
    /* V10 style A: small dots in the top-right corner, as on the histogram (the trace is redrawn
     * under them each time) */
    (void) height; (void) scale;
    monitoring_clip_corner(x_origin + width, y_origin, waveform_clip_r > threshold,
                           waveform_clip_g > threshold, waveform_clip_b > threshold);
    return;
#endif
#ifdef CONFIG_SLIM_MENUS
    int x = x_origin + width - 9;
#else
    int x = x_origin + width + 8;
#endif
    int radius = 5;
    /* evenly spaced around the middle */
    int ym = y_origin + height / 2;
    int step = height / 4;

    (void) scale;
#ifndef CONFIG_SLIM_MENUS
    /* Clear only the three former round points. A filled vertical lane made
     * the external clipping area visibly darker than the rest of the UI. */
    monitoring_fill_dot(x, ym - step, radius, 0);
    monitoring_fill_dot(x, ym,        radius, 0);
    monitoring_fill_dot(x, ym + step, radius, 0);
#endif

    /* Same round RGB clip indicators as the histogram, positioned as a
     * vertical stack just outside the waveform's right border. */
    if (waveform_clip_r > threshold)
        monitoring_fill_dot(x, ym - step, radius, COLOR_RED);
    if (waveform_clip_g > threshold)
        monitoring_fill_dot(x, ym,        radius, COLOR_GREEN2);
    if (waveform_clip_b > threshold)
        monitoring_fill_dot(x, ym + step, radius, COLOR_CYAN);
}

#ifdef CONFIG_SLIM_MENUS
#define WF_TRACE_COLOR COLOR_WHITE    /* the waveform trace (orange was tried: too much) */

/* Columns that got no samples this refresh (the sampling is coarser than the
 * 180 columns in some modes, and while recording) borrow the column to their
 * left, so the trace has no see-through gaps and fills its frame. */
static uint8_t wf_col_src[WAVEFORM_WIDTH];

static void waveform_build_col_src(void)
{
    int last = -1;
    for (int c = 0; c < WAVEFORM_WIDTH; c++)
    {
        int any = 0;
        for (int r = 0; r < WAVEFORM_HEIGHT && !any; r++)
            any = waveform[c + r * WAVEFORM_WIDTH];
        if (any || last < 0) last = c;
        wf_col_src[c] = last;
    }
}

static int waveform_slim_color(uint32_t count)
{
    count = (count * 96) >> 7;
    if (count > 55) return COLOR_RED;
    if (count > 0) return WF_TRACE_COLOR;
    return waveform_bg;
}

/* V10 style A: faint dotted guide lines across the empty background, every 3 stops (the rows a
 * quarter, half and three quarters down: -3, -6 and -9 stops on the raw scale), like the
 * histogram's long ticks */
#define WF_GUIDE_COLOR COLOR_FILM_MUTED
static inline int wf_guide(int color, int x)
{
    return (color == waveform_bg && !(x & 1)) ? WF_GUIDE_COLOR : color;
}

/* V10 waveform (small and Large), drawn into the box x,y,w,h:
 *  - persistence: each raw scan is added to half of what was shown before, so the sparse
 *    samples of one pass fill in into a solid trace (a trace settles in 2-3 passes);
 *  - every source row is counted: when the box is shorter than the 120 rows, the rows that
 *    land on one screen line are added together (before, only one of them was shown, so most
 *    of the samples were lost and the trace looked speckled);
 *  - brightness grades with how many samples land on a pixel (grey, light grey, white), like a
 *    real scope; red stays for clipping only (the dense-area red is gone).
 * The clip dots go in the top-right corner, the guides every 3 stops on the background. */
static uint8_t * wf_persist = 0;
static int wf_persist_seq = -1;

static void wf_persist_update(void)
{
    if (!wf_persist)
    {
        wf_persist = malloc(WAVEFORM_WIDTH * WAVEFORM_HEIGHT);
        if (!wf_persist) return;
        bzero32(wf_persist, WAVEFORM_WIDTH * WAVEFORM_HEIGHT);
        wf_persist_seq = -1;
    }
    if (!slim_wf_from_raw_scan)
    {
        memcpy(wf_persist, waveform, WAVEFORM_WIDTH * WAVEFORM_HEIGHT);   /* no raw: as it is */
        return;
    }
    if (wf_persist_seq == wf_scan_seq) return;     /* this scan is in already */
    wf_persist_seq = wf_scan_seq;
    for (int i = 0; i < WAVEFORM_WIDTH * WAVEFORM_HEIGHT; i++)
    {
        int v = (wf_persist[i] >> 1) + waveform[i];
        wf_persist[i] = MIN(v, 255);
    }
}

static inline int wf_level_color(int sum)
{
    if (sum <= 0) return waveform_bg;
    if (sum == 1) return COLOR_FILM_MUTED;
    if (sum <= 3) return COLOR_FILM_DIM;
    return WF_TRACE_COLOR;
}

static void waveform_draw_slim(int x, int y, int w, int h, int full)
{
    uint8_t * const bvram = bmp_vram();
    if (!bvram || !waveform) return;
    if (w < 32 || h < 16) return;
    wf_persist_update();
    if (!wf_persist) return;

    /* columns with no samples borrow their left neighbour (no see-through gaps) */
    {
        int last = -1;
        for (int c = 0; c < WAVEFORM_WIDTH; c++)
        {
            int any = 0;
            for (int r = 0; r < WAVEFORM_HEIGHT && !any; r++)
                any = wf_persist[c + r * WAVEFORM_WIDTH];
            if (any || last < 0) last = c;
            wf_col_src[c] = last;
        }
    }

    waveform_touch_x = x; waveform_touch_y = y;
    waveform_touch_w = w; waveform_touch_h = h;

    static uint8_t col_of[1024];
    int gw = MIN(w, 1024);
    for (int ox = 0; ox < gw; ox++)
        col_of[ox] = wf_col_src[ox * WAVEFORM_WIDTH / gw];

    for (int oy = 0; oy < h; oy++)
    {
        int yb = y + oy;
        if (yb < BMP_H_MINUS || yb >= BMP_H_PLUS) continue;
        uint8_t * row = bvram + x + yb * BMPPITCH;
        /* source rows (from the top) that land on this line */
        int r0 = oy * WAVEFORM_HEIGHT / h;
        int r1 = (oy + 1) * WAVEFORM_HEIGHT / h;
        if (r1 <= r0) r1 = r0 + 1;
        int guide = (oy == h / 4 || oy == h / 2 || oy == h * 3 / 4);
        for (int ox = 0; ox < gw; ox++)
        {
            int col = col_of[ox], sum = 0;
            for (int rr = r0; rr < r1; rr++)
                sum += wf_persist[col + (WAVEFORM_HEIGHT - 1 - rr) * WAVEFORM_WIDTH];
            int c = wf_level_color(sum);
            row[ox] = guide ? wf_guide(c, ox) : c;
        }
    }

    uint32_t threshold = MAX(waveform_clip_total / 100000, 1);
    if (full)   /* inset from the frame line */
        monitoring_clip_corner(x + w - 6, y + 6, waveform_clip_r > threshold,
                               waveform_clip_g > threshold, waveform_clip_b > threshold);
    else
        monitoring_clip_corner(x + w, y, waveform_clip_r > threshold,
                               waveform_clip_g > threshold, waveform_clip_b > threshold);
}
#endif

/** Draw the waveform image into the bitmap framebuffer.
 *
 * Draw one pixel at a time; it seems to be ok with err70.
 * Since there is plenty of math per pixel this doesn't
 * swamp the bitmap framebuffer hardware.
 */

static void
waveform_draw_image(
    unsigned        x_origin,
    unsigned        y_origin,
    unsigned        height,
    unsigned        scale
)
{
    if (!waveform) return;

    if (!PLAY_OR_QR_MODE)
    {
#ifdef CONFIG_SLIM_MENUS
        /* RAW waveform: same linear scale as RAW histogram, not YUV luma. */
#else
        if (!lv_luma_is_accurate()) return;
#endif
    }

#ifndef CONFIG_SLIM_MENUS
    // Ensure that x_origin is quad-word aligned
    x_origin &= ~3;
#endif
    /* Slim writes pixel by pixel: no rounding, so it sits exactly where it
     * is placed. */
    scale = COERCE(scale, 1, 2);
    
    uint8_t * const bvram = bmp_vram();
    if (!bvram) return;
    unsigned pitch = BMPPITCH;
    unsigned base_width = WAVEFORM_WIDTH * WAVEFORM_FACTOR;
    unsigned draw_width = base_width * scale;
    waveform_touch_x = x_origin;
    waveform_touch_y = y_origin;
    waveform_touch_w = draw_width;
    waveform_touch_h = height;
    if( histogram.max == 0 )
        histogram.max = 1;

    int i, y;

#ifdef CONFIG_SLIM_MENUS
    waveform_build_col_src();
#endif

    // vertical line up to the hist size
    for (int k = 0; k < WAVEFORM_FACTOR; k++)
    {
        for( y=WAVEFORM_HEIGHT-1 ; y>=0 ; y-- )
        {
            int y_bmp = y_origin + y * height / WAVEFORM_HEIGHT + k;
            if (y_bmp < 0) continue;
            if (y_bmp >= BMP_H_PLUS) continue;

            uint8_t * row = bvram + x_origin + y_bmp * pitch;
            //int y_next = (y-1) * height / WAVEFORM_HEIGHT;
            uint32_t pixel = 0;
            int w = base_width;
            for( i=0 ; i<w; i++ )
            {
#ifdef CONFIG_SLIM_MENUS
                int wcol = wf_col_src[i / WAVEFORM_FACTOR];
#else
                int wcol = i / WAVEFORM_FACTOR;
#endif
                uint32_t count = WAVEFORM_UNSAFE( wcol, WAVEFORM_HEIGHT - y - 1);
                if (height < WAVEFORM_HEIGHT)
                { // smooth it a bit to reduce aliasing; not perfect, but works.. sort of
                    count += WAVEFORM_UNSAFE( wcol, WAVEFORM_HEIGHT - y - 1);
                    //~ count /= 2;
                }
                // Scale to a grayscale
#ifdef CONFIG_SLIM_MENUS
                count = (count * 96) >> 7;
                if (monitoring_precision(waveform_draw))
                {
                    int y_up = WAVEFORM_HEIGHT - y - 2;
                    if (y_up >= 0)
                        count += WAVEFORM_UNSAFE( wcol, y_up);
                    count /= 2;
                    count = (count * 88) >> 7;
                    if( count > 45 )
                        count = COLOR_RED;
                    else if( count > 6 )
                        count = WF_TRACE_COLOR;
                    else
                        count = waveform_bg;
                }
                else if( count > 55 )
                    count = COLOR_RED;
                else if( count > 0 )
                    count = WF_TRACE_COLOR;
                else
                    count = waveform_bg;
#else
                count = (count * 42) >> 7;
                if( count > 42 - 5 )
                    count = COLOR_RED;
                else
                if( count >  0 )
                    count += 38 + 5;
                else
                // Draw a series of colored scales
                if( y == (WAVEFORM_HEIGHT*1)>>2 )
                    count = COLOR_BLUE;
                else
                if( y == (WAVEFORM_HEIGHT*2)>>2 )
                    count = 0xE; // pink
                else
                if( y == (WAVEFORM_HEIGHT*3)>>2 )
                    count = COLOR_BLUE;
                else
                    count = waveform_bg; // transparent
#endif

#ifdef CONFIG_SLIM_MENUS
                if (scale == 1)
                {
                    row[i] = count;
                }
                else
#endif
                if (scale == 1)
                {
                    pixel |= (count << ((i & 3)<<3));

                    if( (i & 3) != 3 )
                        continue;

                    // Draw the pixel, rounding down to the nearest
                    // quad word write (and then nop to avoid err70).
                    *(uint32_t*) ALIGN32(row + i) = pixel;
                    pixel = 0;
                }
                else
                {
                    row[i * scale] = count;
                    row[i * scale + 1] = count;
                }
            }
        }
#ifdef CONFIG_SLIM_MENUS
        /* V10 style A: no border; the guide lines go over the empty background afterwards */
#else
        bmp_draw_rect(60, x_origin-1, y_origin-1, draw_width+1, height+1);
#endif
    }
#ifdef CONFIG_SLIM_MENUS
    for (int q = 1; q <= 3; q++)
    {
        int yb = y_origin + height * q / 4;
        if (yb < BMP_H_MINUS || yb >= BMP_H_PLUS) continue;
        uint8_t * row = bvram + x_origin + yb * pitch;
        for (unsigned gx = 0; gx < draw_width; gx++)
            row[gx] = wf_guide(row[gx], gx);
    }
#endif
    waveform_draw_clip_points(x_origin, y_origin, draw_width, height, scale);
}
#endif

static int fps_ticks = 0;

static void waveform_init()
{
#ifdef FEATURE_WAVEFORM
    if (!waveform)
        waveform = malloc(WAVEFORM_WIDTH * WAVEFORM_HEIGHT);
    bzero32(waveform, WAVEFORM_WIDTH * WAVEFORM_HEIGHT);
    waveform_clip_r = waveform_clip_g = waveform_clip_b = 0;
    waveform_clip_total = 0;
#endif
}

static void bvram_mirror_clear()
{
    ASSERT(bvram_mirror_start);
    BMP_LOCK( bzero32(bvram_mirror_start, BMP_VRAM_SIZE); )
    cropmark_cache_dirty = 1;
    cropmarks_mirror_x = cropmarks_mirror_y = -1;
}
void bvram_mirror_init()
{
    if (!bvram_mirror_start)
    {
        #if defined(RSCMGR_MEMORY_PATCH_END)
        extern unsigned int ml_reserved_mem;
        bvram_mirror_start = (uint8_t*) (RESTARTSTART + ml_reserved_mem);
#else
        bvram_mirror_start = (void*)malloc(BMP_VRAM_SIZE);
        #endif
        if (!bvram_mirror_start) 
        {   
            while(1)
            {
                bmp_printf(FONT_MED, 30, 30, "Failed to allocate BVRAM mirror");
                msleep(100);
            }
        }
        // to keep the same addressing mode as with normal BMP VRAM - origin in 720x480 center crop
        bvram_mirror = bvram_mirror_start + BMP_HDMI_OFFSET;
        bvram_mirror_clear();
    }
}

#ifdef FEATURE_FOCUS_PEAK
static int get_focus_color(int thr, int d)
{
#ifdef CONFIG_SLIM_MENUS
    /* Slim focus peaking deliberately has one readable, consistent color. */
    (void)thr;
    (void)d;
    return COLOR_RED;
#else
    return
        focus_peaking_color == 0 ? COLOR_RED :
        focus_peaking_color == 1 ? 7 :
        focus_peaking_color == 2 ? COLOR_BLUE :
        focus_peaking_color == 3 ? 5 :
        focus_peaking_color == 4 ? 14 :
        focus_peaking_color == 5 ? 15 :
        focus_peaking_color == 6 ?  (thr > 50 ? COLOR_RED :
                                     thr > 40 ? 19 /*orange*/ :
                                     thr > 30 ? 15 /*yellow*/ :
                                     thr > 20 ? 5 /*cyan*/ : 
                                     9 /*light blue*/) :
        focus_peaking_color == 7 ? ( d > 50 ? COLOR_RED :
                                     d > 40 ? 19 /*orange*/ :
                                     d > 30 ? 15 /*yellow*/ :
                                     d > 20 ? 5 /*cyan*/ : 
                                     9 /*light blue*/) : 1;
#endif
}
#endif

#ifdef FEATURE_ZEBRA
static inline int zebra_color_word_row(int c, int y)
{
    if (!c) return 0;
    
    uint32_t cw = 0;
    switch(y % 4)
    {
        case 0:
            cw  = c  | c  << 8;
            break;
        case 1:
            cw  = c << 8 | c << 16;
            break;
        case 2:
            cw = c  << 16 | c << 24;
            break;
        case 3:
            cw  = c  << 24 | c ;
            break;
    }
    return cw;
}
#endif

#ifdef FEATURE_FOCUS_PEAK

#define MAX_DIRTY_PIXELS 5000


static int* dirty_pixels = 0;
static uint32_t* dirty_pixel_values = 0;
static int dirty_pixels_num = 0;
//~ static unsigned int* bm_hd_r_cache = 0;
static uint16_t bm_lv_x_cache[BMP_W_PLUS - BMP_W_MINUS];

static void zebra_update_lut()
{
    static int prev_bm2lv_sx = 0;
    int rebuild = 0;

    if(unlikely(prev_bm2lv_sx != bm2lv.sx))
    {
        prev_bm2lv_sx = bm2lv.sx;
        rebuild = 1;
    }
    
    if(unlikely(rebuild))
    {
        int xStart = os.x0 + 8;
        int xEnd = os.x_max - 8;

        for (int x = xStart; x < xEnd; x += 1)
        {
            bm_lv_x_cache[x - BMP_W_MINUS] = BM2LV_X(x) * 2 + 1;
        }        
    }
}

#endif

#ifdef FEATURE_ZEBRA

#ifdef FEATURE_ZEBRA_FAST
static int zebra_digic_dirty = 0;
#endif

static void draw_zebras( int Z )
{
    uint8_t * const bvram = bmp_vram_real();
    int zd = Z && monitoring_enabled(zebra_draw) && (lv_luma_is_accurate() || PLAY_OR_QR_MODE) && (zebra_rec || NOT_RECORDING); // when to draw zebras
#ifdef CONFIG_SLIM_MENUS
    if (slim_hide_zebras_during_dual_iso_recording()) zd = 0;
#endif
    if (zd)
    {
        #ifdef FEATURE_RAW_ZEBRAS
        if (RAW_ZEBRA_ENABLE && can_use_raw_overlays())
        {
            if (raw_overlay_calibration_ready())
            {
                if (lv) draw_zebras_raw_lv();
                else draw_zebras_raw();
            }
            return;
        }
        #endif
        int zlh = zebra_level_hi * 255 / 100 - 1;
        int zll = zebra_level_lo * 255 / 100;

        #ifdef FEATURE_ZEBRA_FAST
        int only_over  = (zebra_level_hi <= 100 && zebra_level_lo ==   0);
        int only_under = (zebra_level_lo  >   0 && zebra_level_hi  > 100);
        int only_one = only_over || only_under;

        // fast zebras
        /*
            C0F140cc configurable "zebra" (actually solid color)
            -------- -------- -------- --------
                                       ******** threshold
                                  ****          bmp palette entry (0-F)
                              ****              zebra color (0-F)
                            *                   type (1=under,0=over)
                     *******                    blinking flags maybe (0=no blink)
         */
        if (zebra_colorspace == 2 && (lv || only_one)) // if both under and over are enabled, fall back to regular zebras in play mode
        {
            zebra_digic_dirty = 1;
            
            // if both zebras are enabled, alternate them (can't display both at the same time)
            // if only one is enabled, show them both
            
            int parity = (get_seconds_clock() / 2) % 2;
            
            int ov = (zebra_level_hi <= 100 && (zebra_level_lo ==   0 || parity == 0));
            int un = (zebra_level_lo  >   0 && (zebra_level_hi  > 100 || parity == 1));
            
            if (ov)
                EngDrvOut(DIGIC_ZEBRA_REGISTER, 0x08000 | (FAST_ZEBRA_GRID_COLOR<<8) | zlh);
            else if (un)
                EngDrvOut(DIGIC_ZEBRA_REGISTER, 0x1B000 | (FAST_ZEBRA_GRID_COLOR<<8) | zll);

            // make invisible diagonal strips onto which the zebras will be displayed
            // only refresh this once per second
            
            static int last_s = 0;
            int s = get_seconds_clock();
            if (s == last_s) return;
            last_s = s;
            
            alter_bitmap_palette_entry(FAST_ZEBRA_GRID_COLOR, 0, 256, 256);
            int off = get_y_skip_offset_for_overlays();
            for(int y = os.y0 + off; y < os.y_max - off; y++)
            {
                #define color_zeb           zebra_color_word_row(FAST_ZEBRA_GRID_COLOR,  y)

                uint32_t * const b_row = (uint32_t*)( bvram        + BM_R(y)       );  // 4 pixels
                uint32_t * const m_row = (uint32_t*)( bvram_mirror + BM_R(y)       );  // 4 pixels
                
                uint32_t* bp;  // through bmp vram
                uint32_t* mp;  // through mirror

                for (int x = os.x0; x < os.x_max; x += 4)
                {
                    bp = b_row + (x >> 2);
                    mp = m_row + (x >> 2);
                    #define BP (*bp)
                    #define MP (*mp)
                    if (BP != 0 && BP != MP) { little_cleanup(bp, mp); continue; }
                    if ((MP & 0x80808080)) continue;
                    
                    BP = MP = color_zeb;
                        
                    #undef MP
                    #undef BP
                }
            }

            return;
        }
        #endif
        
        uint8_t * lvram = get_yuv422_vram()->vram;
        if (!lvram) return;

        int zlr = zlh;
        int zlg = zlh;
        int zlb = zlh;

        // draw zebra in 16:9 frame
        // y is in BM coords
        int off = get_y_skip_offset_for_overlays();
        for(int y = os.y0 + off; y < os.y_max - off; y += 2 )
        {
            #define color_over           zebra_color_word_row(COLOR_RED,  y)
            #define color_under          zebra_color_word_row(COLOR_BLUE, y)
            #define color_over_2         zebra_color_word_row(COLOR_RED,  y+1)
            #define color_under_2        zebra_color_word_row(COLOR_BLUE, y+1)
            
            #define color_rgb_under      zebra_rgb_color(1, 0, 0, 0, y)
            #define color_rgb_under_2    zebra_rgb_color(1, 0, 0, 0, y+1)
            
            #define color_rgb_clipR      zebra_rgb_color(0, 1, 0, 0, y)
            #define color_rgb_clipR_2    zebra_rgb_color(0, 1, 0, 0, y+1)
            #define color_rgb_clipG      zebra_rgb_color(0, 0, 1, 0, y)
            #define color_rgb_clipG_2    zebra_rgb_color(0, 0, 1, 0, y+1)
            #define color_rgb_clipB      zebra_rgb_color(0, 0, 0, 1, y)
            #define color_rgb_clipB_2    zebra_rgb_color(0, 0, 0, 1, y+1)
            
            #define color_rgb_clipRG     zebra_rgb_color(0, 1, 1, 0, y)
            #define color_rgb_clipRG_2   zebra_rgb_color(0, 1, 1, 0, y+1)
            #define color_rgb_clipGB     zebra_rgb_color(0, 0, 1, 1, y)
            #define color_rgb_clipGB_2   zebra_rgb_color(0, 0, 1, 1, y+1)
            #define color_rgb_clipRB     zebra_rgb_color(0, 1, 0, 1, y)
            #define color_rgb_clipRB_2   zebra_rgb_color(0, 1, 0, 1, y+1)
            
            #define color_rgb_clipRGB    zebra_rgb_color(0, 1, 1, 1, y)
            #define color_rgb_clipRGB_2  zebra_rgb_color(0, 1, 1, 1, y+1)

            uint32_t * const v_row = (uint32_t*)( lvram        + BM2LV_R(y)    );  // 2 pixels
            uint32_t * const b_row = (uint32_t*)( bvram        + BM_R(y)       );  // 4 pixels
            uint32_t * const m_row = (uint32_t*)( bvram_mirror + BM_R(y)       );  // 4 pixels
            
            uint32_t* lvp; // that's a moving pointer through lv vram
            uint32_t* bp;  // through bmp vram
            uint32_t* mp;  // through mirror

            for (int x = os.x0; x < os.x_max; x += 4)
            {
                lvp = v_row + (BM2LV_X(x) >> 1);
                bp = b_row + (x >> 2);
                mp = m_row + (x >> 2);
                #define BP (*bp)
                #define MP (*mp)
                #define BN (*(bp + BMPPITCH/4))
                #define MN (*(mp + BMPPITCH/4))
                if (BP != 0 && BP != MP) { little_cleanup(bp, mp); continue; }
                if (BN != 0 && BN != MN) { little_cleanup(bp + (BMPPITCH >> 2), mp + (BMPPITCH >> 2)); continue; }
                if ((MP & 0x80808080) || (MN & 0x80808080)) continue;
                
                if (zebra_colorspace == 1 && !EXT_MONITOR_RCA) // rgb
                {
                    int Y, R, G, B;
                    //~ uyvy2yrgb(*lvp, &Y, &R, &G, &B);
                    COMPUTE_UYVY2YRGB(*lvp, Y, R, G, B);

                    if(unlikely(Y < zll)) // underexposed
                    {
                        BP = MP = color_rgb_under;
                        BN = MN = color_rgb_under_2;
                    }
                    else
                    {
                        //~ BP = MP = zebra_rgb_color(Y < zll, R > zlh, G > zlh, B > zlh, y);
                        //~ BN = MN = zebra_rgb_color(Y < zll, R > zlh, G > zlh, B > zlh, y+1);

                        if (unlikely(R > zlr)) // R clipped
                        {
                            if (unlikely(G > zlg)) // RG clipped
                            {
                                if (B > zlb) // RGB clipped (all of them)
                                {
                                    BP = MP = color_rgb_clipRGB;
                                    BN = MN = color_rgb_clipRGB_2;
                                }
                                else // only R and G clipped
                                {
                                    BP = MP = color_rgb_clipRG;
                                    BN = MN = color_rgb_clipRG_2;
                                }
                            }
                            else // R clipped, G not clipped
                            {
                                if (unlikely(B > zlb)) // only R and B clipped
                                {
                                    BP = MP = color_rgb_clipRB;
                                    BN = MN = color_rgb_clipRB_2;
                                }
                                else // only R clipped
                                {
                                    BP = MP = color_rgb_clipR;
                                    BN = MN = color_rgb_clipR_2;
                                }
                            }
                        }
                        else // R not clipped
                        {
                            if (unlikely(G > zlg)) // R not clipped, G clipped
                            {
                                if (unlikely(B > zlb)) // only G and B clipped
                                {
                                    BP = MP = color_rgb_clipGB;
                                    BN = MN = color_rgb_clipGB_2;
                                }
                                else // only G clipped
                                {
                                    BP = MP = color_rgb_clipG;
                                    BN = MN = color_rgb_clipG_2;
                                }
                            }
                            else // R not clipped, G not clipped
                            {
                                if (unlikely(B > zlb)) // only B clipped
                                {
                                    BP = MP = color_rgb_clipB;
                                    BN = MN = color_rgb_clipB_2;
                                }
                                else // nothing clipped
                                {
                                    BN = MN = BP = MP = 0;
                                }
                            }
                        }
                    }
                }
                else // luma
                {
                    int p0 = (*lvp) >> 8 & 0xFF;
                    if (unlikely(p0 > zlh))
                    {
                        BP = MP = color_over;
                        BN = MN = color_over_2;
                    }
                    else if (unlikely(p0 < zll))
                    {
                        BP = MP = color_under;
                        BN = MN = color_under_2;
                    }
                    else
                        BN = MN = BP = MP = 0;
                }
                    
                #undef MP
                #undef BP
                #undef BN
                #undef MN
            }
        }
    }
}
#endif

#ifdef FEATURE_FOCUS_PEAK

/* superseded by the peak_d2xy algorithm (2012-09-01)
static inline int peak_d1xy(uint8_t* p8)
{
    int p_cc = (int)(*p8);
    int p_rc = (int)(*(p8 + 2));
    int p_cd = (int)(*(p8 + vram_lv.pitch));
    
    int e_dx = ABS(p_rc - p_cc);
    int e_dy = ABS(p_cd - p_cc);
    
    int e = MAX(e_dx, e_dy);
    return peak_scaling[MIN(e, 255)];
}*/

static inline int peak_d2xy_sharpen(uint8_t* p8)
{
    int orig = (int)(*p8);
    int diff = orig * 4 - (int)(*(p8 + 2));
    diff -= (int)(*(p8 - 2));
    diff -= (int)(*(p8 + vram_lv.pitch));
    diff -= (int)(*(p8 - vram_lv.pitch));
    int v = orig + (diff << 2);
    return COERCE(v, 0, 255);
}

static inline int FAST calc_peak(const uint8_t* p8, const int pitch)
{
    // approximate second derivative with a Laplacian kernel:
    //     -1
    //  -1  4 -1
    //     -1
    const int p8_xmin1 = (int)(*(p8 - 2));
    const int p8_xplus1 = (int)(*(p8 + 2));
    const int p8_ymin1 = (int)(*(p8 - pitch));
    const int p8_yplus1 = (int)(*(p8 + pitch));

    int result = ((int)(*p8) * 4);
    result -= p8_xplus1 + p8_xmin1 + p8_yplus1 + p8_ymin1;

    int e = ABS(result);

    if (focus_peaking_filter_edges)
    {
        // filter out strong edges where first derivative is strong
        // as these are usually false positives
        int d1x = ABS(p8_xplus1 - p8_xmin1);
        int d1y = ABS(p8_yplus1 - p8_ymin1);
        int d1 = MAX(d1x, d1y);
        e = MAX(e - ((d1 << focus_peaking_filter_edges) >> 2), 0) * 2;
    }
    return e;
}

static inline int FAST peak_d2xy(const uint8_t* p8)
{
    return calc_peak(p8, vram_lv.pitch);
}

#ifdef FEATURE_FOCUS_PEAK_DISP_FILTER

//~ static inline int peak_blend_solid(uint32_t* s, int e, int thr) { return 0x4C7F4CD5; }
//~ static inline int peak_blend_raw(uint32_t* s, int e) { return (e << 8) | (e << 24); }
static inline int peak_blend_alpha(uint32_t* s, int e)
{
    // e=0 => cold (original color)
    // e=255 => hot (red)
    
    uint8_t* s8u = (uint8_t*)s;
    int8_t*  s8s = (int8_t*)s;

    int y_cold = *(s8u+1);
    int u_cold = *(s8s);
    int v_cold = *(s8s+2);
    
    // red (255,0,0)
    const int y_hot = 76;
    const int u_hot = -43;
    const int v_hot = 127;
    
    int er = 255-e;
    int y = (y_cold * er + y_hot * e) >> 8;
    int u = (u_cold * er + u_hot * e) >> 8;
    int v = (v_cold * er + v_hot * e) >> 8;
    
    return UYVY_PACK(u,y,v,y);
}

static int peak_scaling[256];

void FAST peak_disp_filter()
{
    uint32_t* src_buf;
    uint32_t* dst_buf;
    if (lv)
    {
        display_filter_get_buffers(&src_buf, &dst_buf);
    }
    else if (PLAY_OR_QR_MODE)
    {
        void* aux_buf = (void*)YUV422_HD_BUFFER_2;
        void* current_buf = get_yuv422_vram()->vram;
        if (!current_buf) return;
        int w = get_yuv422_vram()->width;
        int h = get_yuv422_vram()->height;
        int buf_size = w * h * 2;
        memcpy(aux_buf, current_buf, buf_size);
        
        src_buf = aux_buf;
        dst_buf = current_buf;
    }
    else return;

    static int thr = 50;
    static int thr_increment = 1;
    static int thr_delta = 0;
    
    #define FOCUSED_THR 64
    // the percentage selected in menu represents how many pixels are considered in focus
    // let's say above some FOCUSED_THR
    // so, let's scale edge value so that e=thr maps to e=FOCUSED_THR
    for (int i = 0, i_fthr = 0; i < 255; i++, i_fthr += FOCUSED_THR)
        peak_scaling[i] = MIN(i_fthr / thr, 255);
    
    int n_over = 0;
    int n_total = 720 * (os.y_max - os.y0) / 2;

    #define PEAK_LOOP for (int i = 720 * (os.y0/2), max = 720 * (os.y_max/2); i < max; i++)
    // generic loop:
    //~ for (int i = 720 * (os.y0/2); i < 720 * (os.y_max/2); i++)
    //~ {
        //~ int e = peak_compute((uint8_t*)&src_buf[i] + 1);
        //~ dst_buf[i] = peak_blend(&src_buf[i], e, blend_thr);
        //~ if (unlikely(e > FOCUSED_THR)) n_over++;
    //~ }
    
    if (focus_peaking_disp == 4) // raw
    {
        PEAK_LOOP
        {
            int e = peak_d2xy((uint8_t*)&src_buf[i] + 1);
            e = MIN(e * 4, 255);
            dst_buf[i] = (e << 8) | (e << 24);
        }
    }
    
    else if (focus_peaking_grayscale)
    {
        if (focus_peaking_disp == 1) 
        {
            PEAK_LOOP
            {
                int e = peak_d2xy((uint8_t*)&src_buf[i] + 1);
                e = peak_scaling[MIN(e, 255)];
                if (likely(e < FOCUSED_THR)) dst_buf[i] = src_buf[i] & 0xFF00FF00;
                else 
                { 
                    dst_buf[i] = 0x4C7F4CD5; // red
                    n_over++;
                }
            }
        }
        else if (focus_peaking_disp == 2) // alpha
        {
            PEAK_LOOP
            {
                int e = peak_d2xy((uint8_t*)&src_buf[i] + 1);
                e = peak_scaling[MIN(e, 255)];
                if (likely(e < 20)) dst_buf[i] = src_buf[i] & 0xFF00FF00;
                else dst_buf[i] = peak_blend_alpha(&src_buf[i], e);
                if (unlikely(e > FOCUSED_THR)) n_over++;
            }
        }
        else if (focus_peaking_disp == 3) // sharp
        {
            PEAK_LOOP
            {
                int e = peak_d2xy_sharpen((uint8_t*)&src_buf[i] + 1);
                dst_buf[i] = (src_buf[i] & 0xFF000000) | ((e & 0xFF) << 8);
            }
        }
    }
    else // color
    {
        if (focus_peaking_disp == 1) 
        {
            PEAK_LOOP
            {
                int e = peak_d2xy((uint8_t*)&src_buf[i] + 1);
                e = peak_scaling[MIN(e, 255)];
                if (likely(e < FOCUSED_THR)) dst_buf[i] = src_buf[i];
                else 
                { 
                    dst_buf[i] = 0x4C7F4CD5; // red
                    n_over++;
                }
            }
        }
        else if (focus_peaking_disp == 2) // alpha
        {
            PEAK_LOOP
            {
                int e = peak_d2xy((uint8_t*)&src_buf[i] + 1);
                e = peak_scaling[MIN(e, 255)];
                if (likely(e < 20)) dst_buf[i] = src_buf[i];
                else dst_buf[i] = peak_blend_alpha(&src_buf[i], e);
                if (unlikely(e > FOCUSED_THR)) n_over++;
            }
        }
        else if (focus_peaking_disp == 3) // sharp
        {
            PEAK_LOOP
            {
                int e = peak_d2xy_sharpen((uint8_t*)&src_buf[i] + 1);
                dst_buf[i] = (src_buf[i] & 0xFFFF00FF) | ((e & 0xFF) << 8);
            }
        }
    }

    // update threshold for next iteration
    if (1000 * n_over / n_total > (int)focus_peaking_pthr)
    {
        if (thr_delta > 0) thr_increment++; else thr_increment = 1;
        thr += thr_increment;
    }
    else
    {
        if (thr_delta < 0) thr_increment++; else thr_increment = 1;
        thr -= thr_increment;
    }

    thr_increment = COERCE(thr_increment, -10, 10);
    thr = COERCE(thr, 10, 255);
    
    if (focus_peaking_disp == 3) thr = 64;
}
#endif

static void FAST focus_found_pixel(int x, int y, int e, int thr, uint8_t * const bvram)
{    
    int color = get_focus_color(thr, e);
    //~ int color = COLOR_RED;
    color = (color << 8) | color;
    
    uint16_t * const b_row = (uint16_t*)( bvram + BM_R(y) );   // 2 pixels
    uint16_t * const m_row = (uint16_t*)( bvram_mirror + BM_R(y) );   // 2 pixels

    const int x_half = x >> 1;
    uint32_t pixel = b_row[x_half];
    uint32_t mirror = m_row[x_half];
    const int pos = x_half + (BMPPITCH >> 1);
    uint32_t pixel2 = b_row[pos];
    uint32_t mirror2 = m_row[pos];
    if (mirror  & 0x8080) 
        return;
    if (mirror2 & 0x8080)
        return;
    if (pixel  != 0 && pixel  != mirror)
        return;
    if (pixel2 != 0 && pixel2 != mirror2)
        return;

    if (dirty_pixels_num < MAX_DIRTY_PIXELS)
    {
        dirty_pixel_values[dirty_pixels_num] = pixel + (pixel2 << 16);
        dirty_pixels[dirty_pixels_num++] = (void*)&b_row[x_half] - (void*)bvram;
    }

    b_row[x_half] = b_row[pos] = 
    m_row[x_half] = m_row[pos] = color;
}

static void focus_found_pixel_playback(int x, int y, int e, int thr, uint8_t * const bvram)
{    
    int color = get_focus_color(thr, e);

    uint16_t * const b_row = (uint16_t*)( bvram + BM_R(y) );   // 2 pixels
    uint16_t * const m_row = (uint16_t*)( bvram_mirror + BM_R(y) );   // 2 pixels

    const int x_half = x >> 1;
    uint16_t pixel = b_row[x_half];
    uint16_t mirror = m_row[x_half];
    if (mirror  & 0x8080) 
        return;
    if (pixel  != 0 && pixel  != mirror)
        return;

    bmp_putpixel_fast(bvram, x, y, color);
    bmp_putpixel_fast(bvram, x+1, y, color);
}
#endif

// returns how the focus peaking threshold changed
static int FAST
draw_zebra_and_focus( int Z, int F );

#ifdef CONFIG_SLIM_MENUS
/* V10 Focus Boxes (Focus Assist > Focus Boxes): the film frame is cut into a grid of square cells
 * (16 across, whatever the frame's size: S8 gets as many as A35), each cell's fine detail is
 * scored from the Live View picture (how sharply its edges change brightness), and each cell
 * that is in focus gets a white box whose size shows how sharp it is: small just in focus, a
 * big box for the sharpest (like the Varicam LT).  At most FB_MAXBOX, the sharpest first.  Drawn
 * on ML's overlay, so it shows over HDMI too.  While recording, a lighter pass. */
#include "focus-boxes.h"         /* the decisions (FB_MAXC, FB_MAXR, timing, movement), shared with tests/ */

static uint8_t fb_lvl[FB_MAXR][FB_MAXC];  /* box size level drawn in each cell (0 = none, 1 = small .. 3 = big) */
static int fb_valid = 0;
static int fb_x0, fb_y0, fb_cell, fb_cols, fb_rows;   /* the drawing grid */
static int fb_ox, fb_oy;                               /* V10 test 17: how far it floats with the picture */

static int fb_half_of(int lvl)
{
    /* V10 test 19: FB_NSIZE sizes, by how close to the sharpest part of the picture (like the
     * Varicam: look for the biggest) - from a sixth of the cell to two fifths */
    int lo = MAX(fb_cell / 6, 3), hi = MAX(fb_cell * 2 / 5, 7);
    if (lvl < 1) lvl = 1;
    if (lvl > FB_NSIZE) lvl = FB_NSIZE;
    return lo + (hi - lo) * (lvl - 1) / (FB_NSIZE - 1);
}

static void fb_box_at(int col, int row, int lvl, int color, int ox, int oy)
{
    int cx = fb_x0 + ox + col * fb_cell + fb_cell / 2;
    int cy = fb_y0 + oy + row * fb_cell + fb_cell / 2;
    int half = fb_half_of(lvl);
    bmp_draw_rect(color, cx - half, cy - half, 2 * half, 2 * half);
}

static void fb_box(int col, int row, int lvl, int color)
{
    int cx = fb_x0 + fb_ox + col * fb_cell + fb_cell / 2;
    int cy = fb_y0 + fb_oy + row * fb_cell + fb_cell / 2;
    int half = fb_half_of(lvl);
    bmp_draw_rect(color, cx - half, cy - half, 2 * half, 2 * half);
}


/* ------------------------------------------------------------------------------------------------
 * V10 Face Focus: pico (src/picornt.c, MIT, Nenad Markus) finds a face on a half-size copy of the
 * Live View picture, a few times a second, outside the screen lock (it takes a while); the focus
 * box task draws a frame on it, marks on the eyes and a meter under it: how sharp the eye band is
 * against its own recent best (src/face-focus.h), and all of it green when the eyes are at it.
 * The face model (ML/data/FACEFIND.BIN, 210 KB) is loaded when Face Focus is picked, and freed when
 * another Focus Assist is. */
#include "picornt.h"
#include "face-focus.h"
#define FACE_MODEL "ML/DATA/FACEFIND.BIN"
#define FACE_W_MAX 400
#define FACE_H_MAX 300
#define FACE_Q_MIN 5.0f             /* pico's score (summed over the last few findings) for a face */
static uint8_t * face_model = 0;
static int face_model_failed = 0;
static uint8_t * face_img = 0;      /* the half-size picture, pico's workspace and its findings: borrowed
                                     * only while Face Focus is on */
static void * face_ws = 0;
static float * face_rcsq = 0, * face_memory = 0;
static volatile int face_seq = 0;   /* a finding (with or without a face) is ready */
/* V10 Face Focus test 2: the picture's movement (screen px) since the last finding, from the box
 * task's motion tracker, so the remembered findings move with the picture; a fast move clears them */
static volatile int face_shift_x = 0, face_shift_y = 0, face_forget = 0;
static volatile int face_searching = 1;     /* no face shown: search as often as possible */
#define FACE_CHECK_MS 150                   /* with a face shown: a check around it this often (test 3: 500, the
                                             * whole picture each time; a search took 900 ms) */
static volatile int face_res_ok = 0, face_res_x = 0, face_res_y = 0, face_res_s = 0;
static struct face_track face_ft;   /* the face shown (screen px); the finder searches around it */

static void face_free(void)
{
    if (face_model) { fio_free(face_model); face_model = 0; }
    if (face_img) { free(face_img); face_img = 0; }
    if (face_ws) { pico_set_workspace(0); free(face_ws); face_ws = 0; face_rcsq = face_memory = 0; }
    face_model_failed = 0;
}

/* from the focus box task, outside the screen lock */
static void face_detect_step(void)
{
    if (gui_menu_shown() || !lv || lv_dispsize == 10 || !liveview_display_idle() || !get_global_draw()) return;
    if (face_model_failed) return;
    static int last_check = 0;
    int t_start = get_ms_clock();
    if (!face_searching && t_start - last_check < FACE_CHECK_MS) return;
    last_check = t_start;
    if (!face_model)
    {
        int size = 0;
        face_model = read_entire_file(FACE_MODEL, &size);
        if (!face_model || size < 1000)
        {
            if (face_model) { fio_free(face_model); face_model = 0; }
            face_model_failed = 1;
            NotifyBox(5000, "Face Focus: " FACE_MODEL " is missing");
            return;
        }
    }
    if (!face_img)
    {
        face_img = malloc(FACE_W_MAX * FACE_H_MAX);
        int wsz = (pico_workspace_size() + 15) & ~15;
        face_ws = malloc(wsz + (4 * 512 + 4 * 4 * 128) * sizeof(float));
        if (!face_img || !face_ws)
        {
            if (face_img) { free(face_img); face_img = 0; }
            if (face_ws) { free(face_ws); face_ws = 0; }
            face_model_failed = 1; NotifyBox(5000, "Face Focus: no memory"); return;
        }
        pico_set_workspace(face_ws);
        face_rcsq = (float *) ((uint8_t *) face_ws + wsz);
        face_memory = face_rcsq + 4 * 512;
    }

    struct vram_info * vr = get_yuv422_vram();
    if (!vr || !vr->vram || vr->width < 100 || vr->height < 100 || vr->pitch < vr->width * 2) return;
    {
        uint32_t a = ((uint32_t) vr->vram) & ~0x40000000;
        if (a < 0x100000 || a + (uint32_t) vr->pitch * vr->height > 0x20000000) return;
    }
    uint8_t * lvb = (uint8_t *) vr->vram;
    int pitch = vr->pitch, lw = vr->width, lh = vr->height;
    int field = (ext_monitor_hdmi && lh >= 1000);
    if (field) lh /= 2;

    /* about 360 pixels across (the LCD's 720 halved; HDMI's 1920 by 5) */
    int k = MAX(lw / 360, 1);
    int ky = field ? MAX(k / 2, 1) : k;
    int w = MIN(lw / k, FACE_W_MAX), h = MIN(lh / ky, FACE_H_MAX);
    for (int y = 0; y < h; y++)
    {
        const uint8_t * src = lvb + (y * ky) * pitch + 1;
        uint8_t * dst = face_img + y * w;
        for (int x = 0; x < w; x++) dst[x] = src[x * k * 2];
    }

    float * rcsq = face_rcsq, * memory = face_memory;
    #define FACE_NMEM 3
    static int counts[FACE_NMEM], slot = 0;
    /* the remembered findings follow the picture (or go, after a fast move) */
    {
        int sx = face_shift_x, sy = face_shift_y;
        face_shift_x -= sx; face_shift_y -= sy;
        if (face_forget) { face_forget = 0; for (int i = 0; i < FACE_NMEM; i++) counts[i] = 0; }
        else if (sx || sy)
        {
            float dc = (float) BM2LV_DX(sx) / k;
            float dr = (float) (BM2LV_Y(sy) - BM2LV_Y(0)) / (field ? 2 : 1) / ky;
            for (int i = 0; i < FACE_NMEM; i++)
                for (int j = 0; j < counts[i]; j++)
                {
                    memory[i * 4 * 128 + 4 * j + 0] += dr;
                    memory[i * 4 * 128 + 4 * j + 1] += dc;
                }
        }
    }

    /* test 3: with a face shown, search only around it (the frame, moved with the picture), at sizes
     * near its own - quick, so it runs every 150 ms; without one, the whole picture, for faces at
     * least 40 of its 360 pixels across (a ninth of the frame: smaller ones took most of the time,
     * 900 ms a search; too small to judge the eyes anyway) */
    int n, roi = 0;
    if (face_ft.on)
    {
        int fc = BM2LV_X(face_ft.x) / k;
        int fr = (BM2LV_Y(face_ft.y) / (field ? 2 : 1)) / ky;
        int fs = MAX(BM2LV_DX(face_ft.s) / k, 12);
        int rs = fs * 11 / 5;
        int rw = MIN(rs, w), rh = MIN(rs, h);
        int c0 = COERCE(fc - rw / 2, 0, w - rw), r0 = COERCE(fr - rh / 2, 0, h - rh);
        n = find_objects(rcsq, 128, face_model, 0.0f, face_img + r0 * w + c0, rh, rw, w,
                         1.1f, 0.1f, (float) fs * 0.7f, (float) MIN((float) fs * 1.4f, (float) MIN(rw, rh)));
        for (int i = 0; i < n; i++) { rcsq[4 * i + 0] += r0; rcsq[4 * i + 1] += c0; }
        roi = 1;
    }
    else
    {
        /* 41.47 = 20 x 1.2^4: the same sizes as from 20, minus the four smallest (other starting sizes
         * missed faces that fell between the steps) */
        n = find_objects(rcsq, 128, face_model, 0.0f, face_img, h, w, w, 1.2f, 0.1f, 41.47f, (float) MIN(h, w));
    }
    n = update_memory(&slot, memory, counts, FACE_NMEM, 128, rcsq, n, 512);
    n = cluster_detections(rcsq, n);
    int best = -1;
    for (int i = 0; i < n; i++)
        if (rcsq[4 * i + 3] >= FACE_Q_MIN && (best < 0 || rcsq[4 * i + 3] > rcsq[4 * best + 3])) best = i;
    if (best >= 0)
    {
        int lx = (int) (rcsq[4 * best + 1] * k), ly = (int) (rcsq[4 * best + 0] * ky);
        if (field) ly *= 2;
        face_res_x = LV2BM_X(lx);
        face_res_y = LV2BM_Y(ly);
        face_res_s = LV2BM_DX((int) (rcsq[4 * best + 2] * k));
    }
    face_res_ok = best >= 0;
    face_seq++;

    /* test build: how long a search takes on this camera (the whole picture / around a face), once */
    static int tf = 0, sf = 0, tr = 0, sr = 0, told = 0;
    int dt = get_ms_clock() - t_start;
    if (roi) { if (tr < 10) { sr += dt; tr++; } } else if (tf < 5) { sf += dt; tf++; }
    if (!told && tf >= 5 && tr >= 10)
    {
        told = 1;
        NotifyBox(5000, "Face Focus: whole %d ms, around face %d ms", sf / tf, sr / tr);
    }
}

static struct eye_meter face_em;
static int face_drawn = 0, face_dx, face_dy, face_ds, face_dmy, face_dcx, face_dcy;   /* what is on the screen */

static void face_focus_paint(int fx, int fy, int fs, int my, int color, int fill, int x, int y)
{
    bmp_draw_rect(color, fx, fy, fs, fs);
    bmp_draw_rect(color, fx + 1, fy + 1, fs - 2, fs - 2);
    int lx, rx, ey, m = MAX(fs / 12, 4);
    face_eye_marks(x, y, fs, &lx, &rx, &ey);
    bmp_fill(color, lx - m, ey - 1, 2 * m, 3);
    bmp_fill(color, rx - m, ey - 1, 2 * m, 3);
    if (color != COLOR_EMPTY)
    {
        int f = fs * COERCE(fill, 0, 100) / 100;
        bmp_fill(color, fx, my, f, 5);
        bmp_fill(COLOR_BLACK, fx + f, my, fs - f, 5);
    }
    else
    {
        bmp_fill(COLOR_EMPTY, fx, my, fs, 5);
    }
}

static void face_focus_erase_now(void)
{
    if (!face_drawn) return;
    face_focus_paint(face_dx, face_dy, face_ds, face_dmy, COLOR_EMPTY, 0, face_dcx, face_dcy);
    face_drawn = 0;
}

static void face_focus_erase(void) { face_focus_erase_now(); }
static void focus_boxes_clear(int erase)
{
    if (!fb_valid) { face_drawn = 0; return; }
    if (erase) face_focus_erase(); else face_drawn = 0;
    if (erase)
        for (int r = 0; r < fb_rows; r++)
            for (int c = 0; c < fb_cols; c++)
                if (fb_lvl[r][c])
                    fb_box(c, r, fb_lvl[r][c], COLOR_EMPTY);
    fb_valid = 0;
}

/* Sharpness of one cell, contrast-independent: wherever the brightness changes by a real amount
 * over three steps (an edge), how much of that change happens in the single biggest step.  A sharp
 * edge makes the whole jump in one step (close to 100%); blur spreads it evenly over the three
 * (close to 33%).  So the score says "in focus" whatever the contrast, and a blurred picture scores
 * low everywhere: no boxes when nothing is sharp (V10 test 2 compared each cell with the sharpest
 * one, so some boxes always showed).  Only changes that go the edge's way count, so noise scores
 * low too, and changes smaller than the tuning's edge are ignored. */
#define FB_N_MIN    8       /* edges needed in a cell to judge it */

/* V10 test 12: tuned for each kind of readout (the Live View picture is cleaner or noisier in each;
 * the 1:1 formats were the jumpiest).  crop_rec sets focus_boxes_family: 0 = 3x3 (and Canon's own
 * Live View), 1 = 1x3, 2 = 1:1.  edge: the brightness change (0..255) over three steps that counts
 * as an edge (was 14 for all); on: the score from which a cell is in focus (was 54, the dot's; V10
 * test 5: sharp 55-90, blurred 37-50); a box once shown stays until its score drops below off. */
int focus_boxes_family = 0;
static const struct fb_tuning fb_tunings[3] =
{
    { 14, 57, 50, 66, 75 },     /* 3x3 */
    { 16, 64, 58, 72, 80 },     /* 1x3 (V10 test 16, from a recording: soft areas up to ~61, sharp 70-89; was 58 / 51 / 67 / 76) */
    { 14, 57, 50, 66, 75 },     /* 1:1 (test 12 had 18 / 60: no noise boxes at any ISO on a blurred wall,
                                 * but the sharp text in 2/3" 4:3 got none; now as 3x3) */
};
static int fb_c_min = 14;       /* the current family's edge */

/* timing and movement: focus-boxes.h (V10 test 16 replaced test 15's thumbnail "camera moving" mode) */
static struct fb_state fbs;

/* the luma of screen pixels x and x+1 at screen row y, added (one 32-bit read: U Y0 V Y1) */
struct fb_pair_ctx { uint8_t * lvb; int pitch, lw, lh, field; };
static int fb_pair(void * ctx, int x, int y)
{
    struct fb_pair_ctx * k = ctx;
    int lx = BM2LV_X(x) & ~1, ly = BM2LV_Y(y);
    if (k->field) ly /= 2;
    lx = COERCE(lx, 0, k->lw - 2); ly = COERCE(ly, 0, k->lh - 1);
    uint32_t w = *(uint32_t *) (k->lvb + ly * k->pitch + lx * 2);
    return ((w >> 8) & 0xFF) + (w >> 24);
}

/* one edge test: p0..p3 are four pixels a step apart */
static inline void fb_edge(int p0, int p1, int p2, int p3, uint32_t * sum_big, uint32_t * sum_all, int * n)
{
    int s = p3 - p0;
    if (s < fb_c_min && s > -fb_c_min) return;
    int a = p1 - p0, b = p2 - p1, c = p3 - p2;
    if (s < 0) { a = -a; b = -b; c = -c; s = -s; }
    int big = MAX(MAX(a, b), c);
    *sum_big += MIN(big, s); *sum_all += s; (*n)++;
}

/* The Live View buffer is slow to read (V10 test 4: 130 ms a pass reading pixel by pixel), so each
 * cell reads 4 bands of 4 rows (2 while recording), a 32-bit word (2 pixels) at a time, into a local copy, and tests
 * the edges there: across on two of the rows, down at every column. */
#define FB_ROWPX 128

static void fb_cell_measure(uint8_t * lvb, int pitch, int lx0, int lx1, int ly0, int ly1, int dh, int dv,
                            int bands, int * score_out, int * n_out)
{
    uint32_t sum_big = 0, sum_all = 0;
    int n = 0;
    lx0 &= ~1;                                          /* even pixel: word-aligned (UYVY, 4 bytes = 2 pixels) */
    int npx = MIN(lx1 - lx0, FB_ROWPX);
    int hgt = ly1 - ly0;
    *n_out = 0; *score_out = 0;
    if (npx < 3 * dh + 1 || hgt < 3 * dv + 1) return;
    int nw = (npx + 1) / 2;
    uint8_t L[4][FB_ROWPX];
    for (int k = 0; k < bands; k++)
    {
        int y = ly0 + k * (hgt - 3 * dv) / (bands - 1);
        for (int j = 0; j < 4; j++)
        {
            uint32_t * src = (uint32_t *) (lvb + (y + j * dv) * pitch + lx0 * 2);
            uint8_t * dst = L[j];
            for (int i = 0; i < nw; i++)
            {
                uint32_t w = src[i];                    /* U Y0 V Y1 */
                dst[2 * i]     = (w >> 8) & 0xFF;
                dst[2 * i + 1] = w >> 24;
            }
        }
        for (int j = 0; j < 4; j += 2)
        {
            uint8_t * r = L[j];
            for (int x = 0; x + 3 * dh < npx; x += dh)
                fb_edge(r[x], r[x + dh], r[x + 2 * dh], r[x + 3 * dh], &sum_big, &sum_all, &n);
        }
        for (int x = 0; x < npx; x += dh)
            fb_edge(L[0][x], L[1][x], L[2][x], L[3][x], &sum_big, &sum_all, &n);
    }
    *n_out = n;
    *score_out = (n >= FB_N_MIN && sum_all) ? (int) (sum_big * 100 / sum_all) : 0;
}

static void __attribute__((noinline)) focus_boxes_step(void)
{
    int t0 = get_ms_clock();
    static int was_menu = 0, quiet_until = 0;

    /* While recording (V10 test 6): a lighter pass (2 bands per cell instead of 4), as often as
     * in standby (V10 test 8: 500, then 250 ms felt laggy; one pass took 19 ms on average). */

    /* menus: no boxes, and none for 400 ms after one closes (the screen is held black, then
     * repainted: V10 test 4 drew boxes on the black) */
    if (gui_menu_shown()) { was_menu = 1; quiet_until = t0 + 400; focus_boxes_clear(0); return; }
    /* not in the magnified view (SET, x10): that is for checking focus by eye (V10 test 10) */
    if (!focus_boxes || !lv || lv_dispsize == 10 || !liveview_display_idle() || !get_global_draw())
    {
        focus_boxes_clear(was_menu ? 0 : 1);
        was_menu = 0;
        return;
    }
    if (was_menu) { focus_boxes_clear(0); was_menu = 0; }   /* the screen was repainted */
    if (t0 < quiet_until) return;

    /* the tuning for this format's readout; another readout: start again */
    static int last_family = -1;
    int family = COERCE(focus_boxes_family, 0, 2);
    if (family != last_family) { focus_boxes_clear(1); last_family = family; }
    const struct fb_tuning * tu = &fb_tunings[family];
    fb_c_min = tu->edge;

    /* the picture area: the film frame, else the whole Live View area */
    int x1, y1, x2, y2;
    if (!film_canvas_current_rect(&x1, &y1, &x2, &y2))
    {
        x1 = os.x0; y1 = os.y0; x2 = os.x_max - 1; y2 = os.y_max - 1;
    }
    else
    {
        /* V10: with a Frame Guide, only inside it (a box erased over the see-through bands would
         * leave a clear hole in them) */
        extern void film_guide_inner_rows(int * y1, int * y2);
        film_guide_inner_rows(&y1, &y2);
    }
    x1 += 4; y1 += 4; x2 -= 4; y2 -= 4;
    int w = x2 - x1, h = y2 - y1;
    if (w < 40 || h < 30) { focus_boxes_clear(1); return; }

    struct vram_info * vr = get_yuv422_vram();
    if (!vr || !vr->vram || vr->width < 100 || vr->height < 100 || vr->pitch < vr->width * 2) { return; }
    {
        /* a buffer that is not in the camera's RAM (being set up): do not read it */
        uint32_t a = ((uint32_t) vr->vram) & ~0x40000000;
        if (a < 0x100000 || a + (uint32_t) vr->pitch * vr->height > 0x20000000) { return; }
    }
    uint8_t * lvb = (uint8_t *) vr->vram;
    int pitch = vr->pitch;
    int lw = vr->width, lh = vr->height;
    /* HDMI 1080i: the buffer says 1920x1080, but the picture is in its first 540 rows (one field);
     * the screen-to-buffer mapping assumes 1080, so halve it (V10 test 1) */
    int field = (ext_monitor_hdmi && lh >= 1000);
    if (field) lh /= 2;
    int d = MAX(lw / 960, 1);       /* step across: 1 on the 720-wide LCD buffer, 2 at 1920 */
    int dv = 1;                     /* step down: 480 rows on the LCD, 540 in the HDMI field */

    /* V10 test 13: only where there is picture.  In 2/3" 4:3 the frame reaches below the picture
     * (a strip of black), and the edge between them gave a row of boxes along the bottom that stayed
     * until the scene was nearly black.  Trim off any edge band of the frame that is flat black (at
     * most a quarter each side), and 6 px more so the cells stay clear of the boundary. */
    {
        #define FB_LUMA(bx, by) ({                                                                          int _lx = COERCE(BM2LV_X(bx), 0, lw - 1), _ly = BM2LV_Y(by);                                    if (field) _ly /= 2;                                                                            _ly = COERCE(_ly, 0, lh - 1);                                                                   (int) lvb[_ly * pitch + _lx * 2 + 1]; })
        #define FB_FLAT_H(by) ({ int _lo = 255, _hi = 0;                                                    for (int _k = 0; _k < 24; _k++) { int _v = FB_LUMA(x1 + w * _k / 23, by);                           _lo = MIN(_lo, _v); _hi = MAX(_hi, _v); }                                                   (_hi <= 24 && _hi - _lo <= 3); })
        #define FB_FLAT_V(bx) ({ int _lo = 255, _hi = 0;                                                    for (int _k = 0; _k < 24; _k++) { int _v = FB_LUMA(bx, y1 + h * _k / 23);                           _lo = MIN(_lo, _v); _hi = MAX(_hi, _v); }                                                   (_hi <= 24 && _hi - _lo <= 3); })
        int b = y2, t = y1, l = x1, r = x2;
        while (b > y2 - h / 4 && FB_FLAT_H(b)) b -= 2;
        while (t < y1 + h / 4 && FB_FLAT_H(t)) t += 2;
        while (l < x1 + w / 4 && FB_FLAT_V(l)) l += 2;
        while (r > x2 - w / 4 && FB_FLAT_V(r)) r -= 2;
        /* the trim of each side; one that moves by 8 px or less keeps the last (a new grid
         * clears the boxes, so it must not wobble when a dark edge of the scene comes and goes) */
        int trim[4] = { b < y2 ? y2 - b + 6 : 0, t > y1 ? t - y1 + 6 : 0,
                        l > x1 ? l - x1 + 6 : 0, r < x2 ? x2 - r + 6 : 0 };
        static int last_trim[4];
        for (int k = 0; k < 4; k++)
        {
            if (ABS(trim[k] - last_trim[k]) <= 8) trim[k] = last_trim[k];
            last_trim[k] = trim[k];
        }
        y2 -= trim[0]; y1 += trim[1]; x1 += trim[2]; x2 -= trim[3];
        #undef FB_FLAT_H
        #undef FB_FLAT_V
        #undef FB_LUMA
        w = x2 - x1; h = y2 - y1;
        if (w < 40 || h < 30) { focus_boxes_clear(1); return; }
    }

    /* score of any screen rectangle (screen coordinates), and its edge count */
    #define FB_MEASURE(bx, by, bw, bh, bands, score, n) do {                          \
        int _lx0 = BM2LV_X(bx), _lx1 = BM2LV_X((bx) + (bw) - 1);                       \
        int _ly0 = BM2LV_Y(by), _ly1 = BM2LV_Y((by) + (bh) - 1);                       \
        if (field) { _ly0 /= 2; _ly1 /= 2; }                                           \
        _lx0 = COERCE(_lx0, 0, lw - 1); _lx1 = COERCE(_lx1, 0, lw - 1);                \
        _ly0 = COERCE(_ly0, 0, lh - 1); _ly1 = COERCE(_ly1, 0, lh - 1);                \
        fb_cell_measure(lvb, pitch, _lx0, _lx1, _ly0, _ly1, d, dv, (bands), &(score), &(n)); \
    } while (0)

    /* V10 Face Focus: a frame on the face instead of the grid of boxes */
    static int face_mode_was = 0;
    if (focus_assist_mode == FOCUS_ASSIST_FACE)
    {
        if (!fb_valid) face_drawn = 0;                  /* the screen was redrawn: nothing of ours on it */
        if (!face_mode_was)
        {
            /* from a box mode: its boxes go */
            if (fb_valid)
                for (int r = 0; r < fb_rows; r++)
                    for (int c = 0; c < fb_cols; c++)
                        if (fb_lvl[r][c]) fb_box(c, r, fb_lvl[r][c], COLOR_EMPTY);
            memset(fb_lvl, 0, sizeof(fb_lvl));
            face_ft.on = 0;
            eye_meter_reset(&face_em);
            face_mode_was = 1;
        }

        /* the picture's movement since the last pass (the box tracker, on the whole frame): the face
         * frame moves with it between findings; a fast move drops it until it is found again */
        {
            static struct fb_state face_mst;
            static int mst_ok = 0;
            if (!mst_ok) { fb_reset(&face_mst); mst_ok = 1; }
            static int colp[FB_PROF_MAX], rowp[FB_PROF_MAX];
            int nc, nr;
            struct fb_pair_ctx kx = { lvb, pitch, lw, lh, field };
            fb_profiles(fb_pair, &kx, x1, y1, w, h, colp, &nc, rowp, &nr);
            int was_ok = face_mst.prof_ok && nc == face_mst.ncol && nr == face_mst.nrow;
            int mmode = fb_motion(&face_mst, colp, nc, rowp, nr, t0, w, 1, 1);
            if (was_ok)
            {
                if (mmode == FB_STEADY || mmode == FB_BLURRED)
                {
                    int dx = face_mst.last_dx, dy = face_mst.last_dy;
                    face_ft.x += dx; face_ft.y += dy;
                    face_shift_x += dx; face_shift_y += dy;
                }
                else if (mmode == FB_HIDDEN)
                {
                    face_ft.on = 0;                     /* lost the picture: find the face afresh */
                    face_forget = 1;
                }
                /* FB_LOST (a pass or two it cannot follow): the frame stays where it is */
            }
        }

        static int seen_seq = -1;
        int seq = face_seq;
        if (seq != seen_seq)
        {
            seen_seq = seq;
            face_track_update(&face_ft, face_res_ok, face_res_x, face_res_y, face_res_s, t0);
            if (face_ft.fresh) eye_meter_reset(&face_em);
        }
        else if (face_ft.on && t0 - face_ft.last_seen > 3 * FACE_HOLD_MS)
        {
            face_ft.on = 0;                             /* no findings at all (recording, say) */
        }

        face_searching = !face_ft.on;
        int show = face_ft.on, fs = face_ft.s, fx = 0, fy = 0, my = 0, color = COLOR_WHITE;
        if (show && (fs < 24 || fs > w || fs + 12 > h)) show = 0;
        if (show)
        {
            fx = COERCE(face_ft.x - fs / 2, x1, x2 - fs);
            fy = COERCE(face_ft.y - fs / 2, y1, y2 - fs);
            /* the eyes: their band's detail, every pass */
            int bx, by, bw, bh, score = 0, n = 0;
            face_eye_band(fx + fs / 2, fy + fs / 2, fs, &bx, &by, &bw, &bh);
            bx = COERCE(bx, x1, x2 - bw); by = COERCE(by, y1, y2 - bh);
            FB_MEASURE(bx, by, bw, bh, RECORDING ? 2 : 4, score, n);
            eye_meter_update(&face_em, MIN(score, 99), t0);
            color = face_em.confirmed ? COLOR_GREEN1 : COLOR_WHITE;
            my = (fy + fs + 10 < y2) ? fy + fs + 4 : fy - 9;   /* the meter: under the frame, else above */
        }
        if (face_drawn && (!show || fx != face_dx || fy != face_dy || fs != face_ds || my != face_dmy))
            face_focus_erase();
        if (show)
        {
            face_focus_paint(fx, fy, fs, my, color, face_em.fill, fx + fs / 2, fy + fs / 2);
            face_drawn = 1;
            face_dx = fx; face_dy = fy; face_ds = fs; face_dmy = my;
            face_dcx = fx + fs / 2; face_dcy = fy + fs / 2;
        }
        fb_valid = 1;
        return;
    }
    if (face_mode_was)
    {
        if (fb_valid) face_focus_erase();
        face_drawn = 0;
        face_mode_was = 0;
        fb_valid = 0;                                   /* the grid starts again */
    }

    /* 16 cells across the frame, whatever its size (S8 gets as many as A35) */
    int cols = FB_MAXC;
    int cell = w / cols;
    int rows = h / MAX(cell, 1);
    if (rows > FB_MAXR) { rows = FB_MAXR; cell = h / rows; cols = MIN(w / cell, FB_MAXC); }
    if (cell < 8) { cell = 8; cols = MIN(w / cell, FB_MAXC); rows = MIN(h / cell, FB_MAXR); }
    if (cols < 1 || rows < 1) { focus_boxes_clear(1); return; }
    int gx0 = x1 + (w - cols * cell) / 2;
    int gy0 = y1 + (h - rows * cell) / 2;

    /* the drawing grid is the measuring grid (V10 test 14: Boxes II, a grid twice as fine, removed) */
    int dcell = cell, dcols = cols, drows = rows;

    /* a new grid (other frame, size or mode): forget the old boxes (erase them first) */
    if (fb_valid && (gx0 != fb_x0 || gy0 != fb_y0 || dcell != fb_cell || dcols != fb_cols || drows != fb_rows))
        focus_boxes_clear(1);
    if (!fb_valid) fb_reset(&fbs);              /* a new grid, or the screen was redrawn: start again */

    /* how the picture moved since the last pass (focus-boxes.h): hold, hide, or judge the cells */
    int mode;
    {
        static int colp[FB_PROF_MAX], rowp[FB_PROF_MAX];
        int nc, nr;
        struct fb_pair_ctx k = { lvb, pitch, lw, lh, field };
        fb_profiles(fb_pair, &k, gx0, gy0, cols * cell, rows * cell, colp, &nc, rowp, &nr);
        mode = fb_motion(&fbs, colp, nc, rowp, nr, t0, cell, rows, cols);
    }

    /* V10 test 17: the grid floats with the picture (under half a cell): measured there */
    int ox = (mode == FB_HIDDEN) ? 0 : fbs.acc_x, oy = (mode == FB_HIDDEN) ? 0 : fbs.acc_y;

    if (mode == FB_STEADY)
    {
        static uint8_t rat[FB_MAXR][FB_MAXC];
        for (int r = 0; r < rows; r++)
        {
            for (int c = 0; c < cols; c++)
            {
                int score = 0, n = 0;
                int bx = gx0 + c * cell + ox, by = gy0 + r * cell + oy;
                if (bx >= x1 && by >= y1 && bx + cell <= x2 && by + cell <= y2)     /* floated out of the frame: 0 */
                    FB_MEASURE(bx, by, cell, cell, RECORDING ? 2 : 4, score, n);
                rat[r][c] = MIN(score, 99);
            }
        }
        fbs.self_mode = (focus_assist_mode == FOCUS_ASSIST_BOXES);     /* V10: Boxes (Tripod) */
        fb_decide(&fbs, rat, rows, cols, t0, tu);
    }
    /* FB_BLURRED, FB_LOST: the boxes stay as they are (moved with the picture); FB_HIDDEN: none */

    /* V10 test 18: drawn a little ahead on a steady move, where the picture is by the time they show */
    int lx = 0, ly = 0;
    if (mode == FB_STEADY || mode == FB_BLURRED)
        fb_lead(&fbs, get_ms_clock() - t0 + fbs.pass_ms / 2, cell, &lx, &ly);
    int nox = ox + lx, noy = oy + ly;

    /* the levels to draw */
    static uint8_t dl[FB_MAXR][FB_MAXC];
    for (int r = 0; r < rows; r++)
        for (int c = 0; c < cols; c++)
        {
            int L = (mode == FB_HIDDEN) ? 0 : fbs.lvl[r][c];
            if (L)
            {
                /* not over the frame's edge (the grid floats) */
                int half = (L == 1) ? MAX(cell / 6, 3) : (L == 2) ? MAX(cell * 2 / 7, 5) : MAX(cell * 2 / 5, 7);
                int cx = gx0 + nox + c * cell + cell / 2, cy = gy0 + noy + r * cell + cell / 2;
                if (cx - half < x1 || cy - half < y1 || cx + half >= x2 || cy + half >= y2) L = 0;
            }
            dl[r][c] = L;
        }
    #undef FB_MEASURE

    fb_x0 = gx0; fb_y0 = gy0; fb_cell = dcell; fb_cols = dcols; fb_rows = drows;
    if (fb_valid && (nox != fb_ox || noy != fb_oy))
    {
        /* V10 test 18: the boxes moved with the picture.  New ones first, then the old ones go, then
         * the new ones again (erasing an old box cuts a dot where it crosses a new one): there is
         * never a moment with no boxes (test 17 erased them all first: they flickered on pans) */
        int mx = fb_ox - nox, my = fb_oy - noy;             /* old place - new place */
        int whole = (mx % dcell == 0) && (my % dcell == 0);
        for (int r = 0; r < drows; r++)
            for (int c = 0; c < dcols; c++)
                if (dl[r][c]) fb_box_at(c, r, dl[r][c], fb_color, nox, noy);
        for (int r = 0; r < drows; r++)
            for (int c = 0; c < dcols; c++)
            {
                int L = fb_lvl[r][c];
                if (!L) continue;
                if (whole)
                {
                    /* the same box on the same spot (the grid moved a whole cell): leave it */
                    int r2 = r + my / dcell, c2 = c + mx / dcell;
                    if (r2 >= 0 && r2 < drows && c2 >= 0 && c2 < dcols && dl[r2][c2] == L) continue;
                }
                fb_box_at(c, r, L, COLOR_EMPTY, fb_ox, fb_oy);
            }
        fb_ox = nox; fb_oy = noy;
        for (int r = 0; r < drows; r++)
            for (int c = 0; c < dcols; c++)
            {
                fb_lvl[r][c] = dl[r][c];
                if (dl[r][c]) fb_box(c, r, dl[r][c], fb_color);
            }
        fb_valid = 1;
        return;
    }
    fb_ox = nox; fb_oy = noy;
    for (int r = 0; r < drows; r++)
    {
        for (int c = 0; c < dcols; c++)
        {
            int L = dl[r][c];
            if (L != fb_lvl[r][c])
            {
                if (fb_lvl[r][c]) fb_box(c, r, fb_lvl[r][c], COLOR_EMPTY);
                if (L) fb_box(c, r, L, fb_color);
                fb_lvl[r][c] = L;
            }
            else if (L)
                fb_box(c, r, L, fb_color);          /* repaint: other drawing may have covered it (and a new color) */
        }
    }
    fb_valid = 1;
}
#endif

static int FAST
draw_zebra_and_focus( int Z, int F )
{
    if (unlikely(!get_global_draw())) return 0;

    uint8_t * const bvram = bmp_vram_real();
    if (unlikely(!bvram)) return 0;
    if (unlikely(!bvram_mirror)) return 0;
    
    #ifdef FEATURE_ZEBRA
    draw_zebras(Z);
    #endif
    
    #ifdef FEATURE_FOCUS_PEAK
    if (focus_peaking && focus_peaking_disp && !EXT_MONITOR_CONNECTED)
    {
        if (lv) 
        {
            return 0; // it's drawn from display filters routine
        }
        else  // display filters are not called in playback
        {
            if (F != 1) return 0; // problem: we need to update the threshold somehow
            peak_disp_filter(); return 0; 
        }
    }

    static int thr = 50;
    static int thr_increment = 1;
    static int prev_thr = 50;
    static int thr_delta = 0;

    if (F && focus_peaking)
    {
        // clear previously written pixels
        if (unlikely(!dirty_pixels)) dirty_pixels = malloc(MAX_DIRTY_PIXELS * sizeof(int));
        if (unlikely(!dirty_pixels)) return -1;
        if (unlikely(!dirty_pixel_values)) dirty_pixel_values = malloc(MAX_DIRTY_PIXELS * sizeof(int));
        if (unlikely(!dirty_pixel_values)) return -1;
        int i;
        for (i = 0; i < dirty_pixels_num; i++)
        {
            #define B1 *(uint16_t*)(bvram + dirty_pixels[i])
            #define B2 *(uint16_t*)(bvram + dirty_pixels[i] + BMPPITCH)
            #define M1 *(uint16_t*)(bvram_mirror + dirty_pixels[i])
            #define M2 *(uint16_t*)(bvram_mirror + dirty_pixels[i] + BMPPITCH)

            if (likely((B1 == 0 || B1 == M1)) && likely((B2 == 0 || B2 == M2)))
            {
                B1 = M1 = dirty_pixel_values[i] & 0xFFFF;
                B2 = M2 = dirty_pixel_values[i] >> 16;
            }
            #undef B1
            #undef B2
            #undef M1
            #undef M2
        }
        dirty_pixels_num = 0;
        
        uint32_t vram = (uint32_t)CACHEABLE(YUV422_LV_BUFFER_DISPLAY_ADDR);
        if (!vram) return 0;
        
        int off = get_y_skip_offset_for_overlays();
#ifdef CONFIG_SLIM_MENUS
        /* Preserve the status-bar/letterbox boundary exclusion: these pixels
         * are display transitions, not focus detail. */
        const int focus_guard = 18;
#else
        const int focus_guard = 8;
#endif
        int yStart = os.y0 + off + focus_guard;
        int yEnd = os.y_max - off - focus_guard;
        int xStart = os.x0 + focus_guard;
        int xEnd = os.x_max - focus_guard;
        int n_over = 0;

        #ifdef FEATURE_ANAMORPHIC_PREVIEW
        yStart = anamorphic_squeeze_bmp_y(yStart);
        yEnd   = anamorphic_squeeze_bmp_y(yEnd);
        #endif

        const uint8_t* p8; // that's a moving pointer
        
        zebra_update_lut();

        /** simple Laplacian filter
         *     -1
         *  -1  4 -1
         *     -1
         * 
         * Big endian:
         *  uyvy uyvy uyvy
         *  uyvy uYvy uyvy
         *  uyvy uyvy uyvy
         */

        int n_total = 0;
        if (lv) // fast, realtime
        {
            n_total = ((yEnd - yStart) * (xEnd - xStart)) / 6;
            for(int y = yStart; y < yEnd; y += 3)
            {
                uint32_t row = vram + BM2LV_R(y);
                
                for (int x = xStart; x < xEnd; x += 2)
                {
                    p8 = (uint8_t *)(row + bm_lv_x_cache[x - BMP_W_MINUS]);
                     
                    int e = peak_d2xy(p8);
                    
                    /* executed for 1% of pixels */
                    if (unlikely(e >= thr))
                    {
                        n_over++;
                        if (unlikely(dirty_pixels_num >= MAX_DIRTY_PIXELS)) break; // threshold too low, abort
                        focus_found_pixel(x, y, e, thr, bvram);
                    }
                }
            }
        }
        else // playback - can be slower and more accurate
        {
            n_total = ((yEnd - yStart) * (xEnd - xStart));
            for(int y = yStart; y < yEnd; y ++)
            {
                uint32_t row = vram + BM2LV_R(y);
                
                for (int x = xStart; x < xEnd; x ++)
                {
                    p8 = (uint8_t *)(row + bm_lv_x_cache[x - BMP_W_MINUS]);
                    int e = peak_d2xy(p8);
                    
                    /* executed for 1% of pixels */
                    if (unlikely(e >= thr))
                    {
                        n_over++;

                        if (unlikely(dirty_pixels_num >= MAX_DIRTY_PIXELS)) // threshold too low, abort
                            break;

                        if (F==1) focus_found_pixel_playback(x, y, e, thr, bvram);
                    }
                }
            }
        }

        //~ bmp_printf(FONT_LARGE, 10, 50, "%d ", thr);
        
        if (1000 * n_over / n_total > (int)focus_peaking_pthr)
        {
            if (thr_delta > 0) thr_increment++; else thr_increment = 1;
            thr += thr_increment;
        }
        else
        {
            if (thr_delta < 0) thr_increment++; else thr_increment = 1;
            thr -= thr_increment;
        }

        thr_increment = COERCE(thr_increment, -5, 5);
        int thr_min = 15;
        thr = COERCE(thr, thr_min, 255);


        thr_delta = thr - prev_thr;
        prev_thr = thr;

        if (n_over > MAX_DIRTY_PIXELS)
            return thr_delta;
    }

    return thr_delta;
    #endif
    
    return 0;
}

static void guess_focus_peaking_threshold()
{
#ifdef FEATURE_FOCUS_PEAK
    if (!focus_peaking) return;
    int prev_thr_delta = 1234;
    for (int i = 0; i < 50; i++)
    {
        int thr_delta = draw_zebra_and_focus(0,2);
        //~ bmp_printf(FONT_LARGE, 0, 0, "%x ", thr_delta); msleep(1000);
        if (!thr_delta) break;
        if (prev_thr_delta != 1234 && SGN(thr_delta) != SGN(prev_thr_delta)) break;
        prev_thr_delta = thr_delta;
    }
#endif
}


// clear only zebra, focus assist and whatever else is in BMP VRAM mirror
static void
clrscr_mirror( void )
{
    if (!lv && !PLAY_OR_QR_MODE) return;
    if (!get_global_draw()) return;

    uint8_t * const bvram = bmp_vram();
    if (!bvram) return;
    if (!bvram_mirror) return;

    int x, y;
    for( y = os.y0; y < os.y_max; y++ )
    {
        for( x = os.x0; x < os.x_max; x += 4 )
        {
            uint32_t* bp = (uint32_t*)bvram        + BM(x,y)/4;
            uint32_t* mp = (uint32_t*)bvram_mirror + BM(x,y)/4;
            #define BP (*bp)
            #define MP (*mp)
            if (BP != 0)
            { 
                if (BP == MP) BP = MP = 0;
                else little_cleanup(bp, mp);
            }           
            #undef MP
            #undef BP
        }
    }
}

#ifdef CONFIG_SLIM_MENUS
static MENU_UPDATE_FUNC(monitoring_mode_display)
{
    MENU_SET_VALUE("%s", CURRENT_VALUE ? "ON" : "OFF");
}

/* Zebras have a third Slim mode; unlike Histogram/Waveform, its displayed
 * text must not be collapsed to the generic OFF/ON monitoring label. */
static MENU_UPDATE_FUNC(zebra_slim_mode_display)
{
    MENU_SET_VALUE("%s",
        CURRENT_VALUE == 0 ? "OFF" :
        CURRENT_VALUE == ZEBRA_MODE_OVER ? "Over" : "Over+Under");
}
#endif
#ifdef FEATURE_ZEBRA
static MENU_UPDATE_FUNC(zebra_draw_display)
{
    unsigned z = CURRENT_VALUE;
    
    int over_disabled = (zebra_level_hi > 100);
    int under_disabled = (zebra_level_lo == 0);
    
    if (z)
    {
#ifdef CONFIG_SLIM_MENUS
        MENU_SET_VALUE("RAW RGB");
#else
        MENU_SET_VALUE(
            "%s, ",
            zebra_colorspace == 0 ? "Luma" :
            zebra_colorspace == 1 ? "RGB" : "LumaFast"
        );
    
        if (over_disabled)
        {
            MENU_APPEND_VALUE(
                "under %d%%",
                zebra_level_lo
            );
        }
        else if (under_disabled)
        {
            MENU_APPEND_VALUE(
                "over %d%%",
                zebra_level_hi
            );
        }
        else
        {
            MENU_APPEND_VALUE(
                "%d..%d%%",
                zebra_level_lo, zebra_level_hi
            );
        }
#endif
    }

    #ifdef FEATURE_RAW_ZEBRAS
    if (z && can_use_raw_overlays_menu())
    {
        raw_zebra_update(entry, info);
#ifndef CONFIG_SLIM_MENUS
        if (RAW_ZEBRA_ENABLE) MENU_SET_VALUE("RAW RGB");
#endif
    }
    #endif
}

static MENU_UPDATE_FUNC(zebra_param_not_used_for_raw)
{
    #ifdef FEATURE_RAW_ZEBRAS
    if (raw_zebra_enable && can_use_raw_overlays_menu())
        MENU_SET_WARNING(RAW_ZEBRA_ENABLE ? MENU_WARN_NOT_WORKING : MENU_WARN_ADVICE, "Not used for RAW zebras.");
    #endif
}

static MENU_UPDATE_FUNC(zebra_level_display)
{
    int level = CURRENT_VALUE;
    if (level == 0 || level > 100)
    {
        MENU_SET_VALUE("Disabled");
        MENU_SET_ICON(MNI_PERCENT_OFF, 0);
        MENU_SET_ENABLED(0);
    }
    else
    {
        MENU_SET_VALUE(
            "%d%% (%d)",
            level, 0, 
            (level * 255 + 50) / 100
        );
    }
    
    zebra_param_not_used_for_raw(entry, info);
}
#endif


#ifdef FEATURE_FOCUS_PEAK
static MENU_UPDATE_FUNC(focus_peaking_display)
{
    unsigned f = CURRENT_VALUE;
    if (f)
        MENU_SET_VALUE(
            "ON,%d.%d,%s%s",
            focus_peaking_pthr / 10, focus_peaking_pthr % 10, 
            focus_peaking_color == 0 ? "R" :
            focus_peaking_color == 1 ? "G" :
            focus_peaking_color == 2 ? "B" :
            focus_peaking_color == 3 ? "C" :
            focus_peaking_color == 4 ? "M" :
            focus_peaking_color == 5 ? "Y" :
            focus_peaking_color == 6 ? "global" :
            focus_peaking_color == 7 ? "local" : "err",
            focus_peaking_grayscale ? ",Gray" : ""
        );
}

static void focus_peaking_adjust_thr(void* priv, int delta)
{
    focus_peaking_pthr = (int)focus_peaking_pthr + (focus_peaking_pthr < 10 ? 1 : 5) * delta;
    if ((int)focus_peaking_pthr > 50) focus_peaking_pthr = 1;
    if ((int)focus_peaking_pthr <= 0) focus_peaking_pthr = 50;
}
#endif

#ifdef FEATURE_WAVEFORM
static MENU_UPDATE_FUNC(waveform_print)
{
    if (monitoring_enabled(waveform_draw))
        MENU_SET_VALUE(
            waveform_size == 0 ? "Small" : 
            waveform_size == 1 ? "Large" : 
                                 "FullScreen"
        );
}
#endif

#ifdef FEATURE_GLOBAL_DRAW
static MENU_UPDATE_FUNC(global_draw_display)
{
    if (disp_profiles_0)
    {
        MENU_SET_RINFO("DISP %d", get_disp_mode());
        if (entry->selected && info->can_custom_draw) bmp_printf(FONT(FONT_MED, COLOR_CYAN, COLOR_BLACK), 700 - font_med.width * strlen(Q_BTN_NAME), info->y + font_large.height, Q_BTN_NAME);
    }

    if (lv && lv_disp_mode && ZEBRAS_IN_LIVEVIEW)
        MENU_SET_WARNING(MENU_WARN_NOT_WORKING, "Press " INFO_BTN_NAME " (outside ML menu) to turn Canon displays off.");
    if (global_draw && lv && !ZEBRAS_IN_LIVEVIEW)
    {
        MENU_SET_ENABLED(0);
    }
    if (global_draw && !lv && !ZEBRAS_IN_QUICKREVIEW)
    {
        MENU_SET_ENABLED(0);
    }
}
#endif

#ifdef FEATURE_MAGIC_ZOOM
static MENU_UPDATE_FUNC(zoom_overlay_display)
{
    if (zoom_overlay_enabled) MENU_SET_VALUE(
        "%s%s%s%s%s",
        zoom_overlay_trigger_mode == 0 ? "err" :
#ifdef CONFIG_ZOOM_BTN_NOT_WORKING_WHILE_RECORDING
        zoom_overlay_trigger_mode == 1 ? "HalfS, " :
        zoom_overlay_trigger_mode == 2 ? "Focus, " :
        zoom_overlay_trigger_mode == 3 ? "F+HS, " : "ALW, ",
#else
        zoom_overlay_trigger_mode == 1 ? "Zrec, " :
        zoom_overlay_trigger_mode == 2 ? "F+Zr, " :
        zoom_overlay_trigger_mode == 3 ? "(+), " : "ALW, ",
#endif

        zoom_overlay_trigger_mode == 0 ? "" :
            zoom_overlay_size == 0 ? "Small, " :
            zoom_overlay_size == 1 ? "Med, " :
            zoom_overlay_size == 2 ? "Large, " : "FullScreen",

        zoom_overlay_trigger_mode == 0 || zoom_overlay_size == 3 ? "" :
            zoom_overlay_pos == 0 ? "AFbox, " :
            zoom_overlay_pos == 1 ? "TL, " :
            zoom_overlay_pos == 2 ? "TR, " :
            zoom_overlay_pos == 3 ? "BR, " :
            zoom_overlay_pos == 4 ? "BL, " : "err",

        zoom_overlay_trigger_mode == 0 || zoom_overlay_size == 3 ? "" :
            zoom_overlay_x == 0 ? "1:1" :
            zoom_overlay_x == 1 ? "2:1" :
            zoom_overlay_x == 2 ? "3:1" :
            zoom_overlay_x == 3 ? "4:1" : "err",

        zoom_overlay_trigger_mode == 0 || zoom_overlay_size == 3 ? "" :
            zoom_overlay_split == 0 ? "" :
            zoom_overlay_split == 1 ? ", Ss" :
            zoom_overlay_split == 2 ? ", Sz" : "err"

    );

    if (EXT_MONITOR_RCA)
        MENU_SET_WARNING(MENU_WARN_NOT_WORKING, "Focus Magnifier does not work with SD monitors");
    else if (hdmi_code >= 5)
        MENU_SET_WARNING(MENU_WARN_NOT_WORKING, "Focus Magnifier does not work in HDMI 1080i.");
    #if defined(CONFIG_DISPLAY_FILTERS) && defined(CONFIG_CAN_REDIRECT_DISPLAY_BUFFER) && !defined(CONFIG_CAN_REDIRECT_DISPLAY_BUFFER_EASILY)
    extern int display_broken_for_mz(); /* tweaks.c */
    if (display_broken_for_mz())
        MENU_SET_WARNING(MENU_WARN_NOT_WORKING, "After using display filters, go outside Live View and back.");
    #endif
#if !defined(CONFIG_EOSM)
    else if (is_movie_mode() && video_mode_fps > 30)
        MENU_SET_WARNING(MENU_WARN_NOT_WORKING, "Focus Magnifier does not work well in current video mode");
    #endif
    else if (is_movie_mode() && video_mode_crop && zoom_overlay_size == 3)
        MENU_SET_WARNING(MENU_WARN_NOT_WORKING, "Full-screen Focus Magnifier does not work in crop mode");
    else if (zoom_overlay_enabled && zoom_overlay_trigger_mode && !get_zoom_overlay_trigger_mode() && get_global_draw()) // MZ enabled, but for some reason it doesn't work in current mode
        MENU_SET_WARNING(MENU_WARN_NOT_WORKING, "Focus Magnifier is not available in this mode");
}
#endif

#ifdef FEATURE_SPOTMETER
static MENU_UPDATE_FUNC(spotmeter_menu_display)
{
    if (spotmeter_draw)
    {
        MENU_SET_VALUE(
            "%s%s",
            
            spotmeter_formula == 0 ? "Percent" :
            spotmeter_formula == 1 ? "0..255" :
            spotmeter_formula == 2 ? "RGB" :          
            spotmeter_formula == 3 ? "RAW" : "Percent RGB",

            spotmeter_draw && spotmeter_position ? ", AFbox" : ""
        );
        
        #ifdef FEATURE_RAW_SPOTMETER
        if (spotmeter_formula == 3)
        {
            menu_checkdep_raw(entry, info);
        }
        #endif
    }
}
#endif

void get_spot_yuv_ex(int size_dxb, int dx, int dy, int* Y, int* U, int* V, int draw, int erase)
{
    struct vram_info *  vram = get_yuv422_vram();

    if( !vram->vram )
        return;
    const uint16_t*     vr = (void*) vram->vram;
    const unsigned      width = vram->width;
    //~ const unsigned      pitch = vram->pitch;
    //~ const unsigned      height = vram->height;
    int                 x, y;

    int xcb = os.x0 + os.x_ex/2 + dx;
    int ycb = os.y0 + os.y_ex/2 + dy;
    int xcl = BM2LV_X(xcb);
    int ycl = BM2LV_Y(ycb);
    int dxl = BM2LV_DX(size_dxb);

    if (erase)
    {
        // clean previous marker
        static int spy_pre_xcb = -1;
        static int spy_pre_ycb = -1;
        if ( spy_pre_xcb != -1 && spy_pre_ycb != -1  && (spy_pre_xcb != xcb || spy_pre_ycb != ycb) ) {
            bmp_draw_rect(0, spy_pre_xcb - size_dxb, spy_pre_ycb - size_dxb, 2*size_dxb, 2*size_dxb);
        }
        spy_pre_xcb = xcb;
        spy_pre_ycb = ycb;
    }
    
    if (draw)
    {
        bmp_draw_rect(COLOR_WHITE, xcb - size_dxb, ycb - size_dxb, 2*size_dxb, 2*size_dxb);
    }
    
    unsigned sy = 0;
    int32_t su = 0, sv = 0; // Y is unsigned, U and V are signed
    // Sum the values around the center
    for( y = ycl - dxl ; y <= ycl + dxl ; y++ )
    {
        for( x = xcl - dxl ; x <= xcl + dxl ; x++ )
        {
            uint16_t p = vr[ x + y * width ];
            sy += (p >> 8) & 0xFF;
            if (x % 2) sv += (int8_t)(p & 0x00FF); else su += (int8_t)(p & 0x00FF);
        }
    }

    const int dx1_two_plus1 = (2 * dxl + 1);
    const int val = (dxl + 1) * dx1_two_plus1;
    sy /= dx1_two_plus1 * dx1_two_plus1;
    su /= val;
    sv /= val;

    *Y = sy;
    *U = su;
    *V = sv;
}

void get_spot_yuv(int dxb, int* Y, int* U, int* V)
{
    get_spot_yuv_ex(dxb, 0, 0, Y, U, V, 1, 0);
}

// for surface cleaning
static int spm_pre_xcb = -1;
static int spm_pre_ycb = -1;

int get_spot_motion(int dxb, int xcb, int ycb, int draw)
{
    struct vram_info *  vram = get_yuv422_vram();

    if( !vram->vram )
        return 0;
    const uint16_t*     vr1 = (void*)YUV422_LV_BUFFER_DISPLAY_ADDR;
    const uint16_t*     vr2 = (void*)get_fastrefresh_422_buf();
    uint8_t * const     bm = bmp_vram();
    if (!bm) return 0;
    const unsigned      width = vram->width;
    int                 x, y;


    const int xcl = BM2LV_X(xcb);
    const int ycl = BM2LV_Y(ycb);
    const int dxl = BM2LV_DX(dxb);

	// surface cleaning
	if ( spm_pre_xcb != -1 && spm_pre_ycb != -1 && draw && (spm_pre_xcb != xcb || spm_pre_ycb != ycb) ) {
		int p_xcl = BM2LV_X(spm_pre_xcb);
		int p_ycl = BM2LV_Y(spm_pre_ycb);
		int ymax = p_ycl + dxl+5;
		int xmax = p_xcl + dxl+5;
		int x, y;
		for( y = p_ycl - (dxl+5) ; y <= ymax ; y++ ) {
		    const int yskip = y * BMPPITCH;
		    for( x = p_xcl - (dxl+5) ; x <= xmax ; x++ )
		    {
		        bm[x + yskip] = 0;
		    }
		}
	}

	spm_pre_xcb = xcb;
	spm_pre_ycb = ycb;

    for (int ddxb = dxb; ddxb < dxb+5; ddxb++) {
		draw_line(xcb - ddxb, ycb - ddxb, xcb + ddxb, ycb - ddxb, COLOR_WHITE);
		draw_line(xcb + ddxb, ycb - ddxb, xcb + ddxb, ycb + ddxb, COLOR_WHITE);
		draw_line(xcb + ddxb, ycb + ddxb, xcb - ddxb, ycb + ddxb, COLOR_WHITE);
		draw_line(xcb - ddxb, ycb + ddxb, xcb - ddxb, ycb - ddxb, COLOR_WHITE);
    }

    unsigned D = 0;
    for( y = ycl - dxl ; y <= ycl + dxl ; y++ )
    {
        const int yskip = y * width;
        const int y_skip_pitch = y * BMPPITCH;
        for( x = xcl - dxl ; x <= xcl + dxl ; x++ )
        {
            const int pos = x + yskip;
            int p1 = (vr1[pos] >> 8) & 0xFF;
            int p2 = (vr2[pos] >> 8) & 0xFF;
            int dif = ABS(p1 - p2);
            D += dif;
            if (draw) bm[x + y_skip_pitch] = falsecolor_value_ex(5, dif & 0xFF);
        }
    }

    D <<= 1;
    const int val = (2 * dxl + 1);
    D /= val * val;
    return D;
}

int get_spot_focus(int dxb)
{
    struct vram_info *  vram = get_yuv422_vram();

    if( !vram->vram )
        return 0;
    const uint32_t*     vr = (uint32_t*) vram->vram; // 2px
    const unsigned      width = vram->width;
    //~ const unsigned      pitch = vram->pitch;
    //~ const unsigned      height = vram->height;
    int                 x, y;
    
    unsigned sf = 0;
    unsigned br = 0;

    int xcb = os.x0 + os.x_ex/2;
    int ycb = os.y0 + os.y_ex/2;
    int xcl = BM2LV_X(xcb);
    int ycl = BM2LV_Y(ycb);
    int dxl = BM2LV_DX(dxb);
    
    // Sum the absolute difference of values around the center
    for( y = ycl - dxl ; y <= ycl + dxl ; y++ )
    {
        const int yskip = y * (width >> 1);
        for( x = xcl - dxl ; x <= xcl + dxl ; x++ )
        {
            uint32_t p = vr[ x/2 + yskip ];
            int32_t p0 = (p >> 24) & 0xFF;
            int32_t p1 = (p >>  8) & 0xFF;
            sf += ABS(p1 - p0);
            br += p1 + p0;
        }
    }
    return sf / (br >> 14);
}

#ifdef FEATURE_SPOTMETER

#ifdef CONFIG_SLIM_MENUS
/* (style A: see spotmeter_slim_step) V10 Spot Meter: a raw stop meter, like a handheld light meter.  It reads the raw sensor data in a
 * small square (the focus point, or the centre) and shows how many stops brighter or darker than
 * middle grey it is: 0.0 is middle grey, +1.5 is 1 1/2 stops brighter, -2.0 two stops darker.
 * Middle grey is a fixed point SM_GREY below raw clipping: 18 % grey when the raw is developed with
 * clipping at 1.0 (MLV App, Resolve, at exposure 0), which is log2(1 / 0.18) = 2.47 stops.  So the
 * reading never depends on Picture Style or the preview.  The green channel is read (most of the
 * brightness), and a red / green / blue dot shows when that channel reaches raw clipping (the same rule
 * as the histogram's clip dots).  No raw data (H.264, a menu, the x10 view): no reading. */
#define SM_GREY_X100 247        /* middle grey, in 1/100 stops below raw clipping */
#define SM_HALF      8          /* the square: 17 x 17 screen pixels */
#define SM_REFRESH   250        /* ms */

static int sm_drawn = 0;
static int sm_sx, sm_sy;                    /* square centre (screen) */
static int sm_bx, sm_by, sm_bw, sm_bh;      /* label box */

static void sm_restore(int x, int y, int w, int h)
{
    if (!film_canvas_restore_area(x, y, w, h))
        bmp_fill(COLOR_EMPTY, x, y, w, h);
}

static void spotmeter_slim_hide(void)
{
    if (!sm_drawn) return;
    sm_drawn = 0;
    sm_restore(sm_sx - SM_HALF - 1, sm_sy - SM_HALF - 1, 2 * SM_HALF + 3, 2 * SM_HALF + 3);
    sm_restore(sm_bx, sm_by, sm_bw, sm_bh);
}

/* raw reading of the square: 1/100 stops from middle grey, *clip = clipped channels (1 R, 2 G, 4 B);
 * returns 0 when there is no raw data to read */
static int spotmeter_slim_read(int xcb, int ycb, int * stops100, int * clip)
{
    if (!can_use_raw_overlays() || !raw_update_params() || !raw_overlay_calibration_ready()) return 0;
    int white = raw_info.white_level;
    if (white > 16383) white = 15000;
    int xcr = BM2RAW_X(xcb), ycr = BM2RAW_Y(ycb);
    int dxr = MAX(BM2RAW_DX(SM_HALF), 4), dyr = MAX(BM2RAW_DY(SM_HALF), 2);
    int64_t sum = 0; int n = 0, c = 0;
    for (int y = (ycr - dyr) & ~1; y <= ycr + dyr; y += 2)
    {
        if (y < raw_info.active_area.y1 + 2 || y > raw_info.active_area.y2 - 2) continue;
        for (int x = (xcr - dxr) & ~7; x <= xcr + dxr; x += 8)    /* one sample per 8-pixel block */
        {
            if (x < raw_info.active_area.x1 || x > raw_info.active_area.x2 - 8) continue;
            int g = raw_green_pixel_dark(x, y);
            if (raw_red_pixel_dark(x, y) >= white)  c |= 1;
            if (g >= white)                         c |= 2;
            if (raw_blue_pixel_dark(x, y) >= white) c |= 4;
            sum += g; n++;
        }
    }
    if (!n) return 0;
    int g = (int) (sum / n);
    *stops100 = (int) (raw_to_ev(g) * 100.0f) + SM_GREY_X100;
    *clip = c;
    return 1;
}

static void spotmeter_slim_step(void)
{
    if (gui_menu_shown() || !lv || !get_global_draw() || lv_dispsize == 10 || digic_zoom_overlay_enabled())
    {
        if (!gui_menu_shown()) spotmeter_slim_hide(); else sm_drawn = 0;   /* a menu repaints the screen */
        return;
    }

    /* where: the focus point (1x view), else the centre of the picture */
    int xcb = os.x0 + os.x_ex / 2, ycb = os.y0 + os.y_ex / 2;
    if (spotmeter_position == 1 && lv_dispsize == 1)
    {
        int ax = 360, ay = 240;
        get_afframe_pos(720, 480, &ax, &ay);
        xcb = N2BM_X(ax); ycb = N2BM_Y(ay);
    }
    xcb = COERCE(xcb, os.x0 + 50, os.x_max - 50);
    ycb = COERCE(ycb, os.y0 + 50, os.y_max - 50);

    int v100 = 0, clip = 0;
    int ok = spotmeter_slim_read(xcb, ycb, &v100, &clip);

    /* steadier: averaged over the last few readings, but a change of half a stop is taken at once */
    static int s100 = 0, have = 0;
    if (!ok) have = 0;
    else if (!have || ABS(v100 - s100) >= 50) { s100 = v100; have = 1; }
    else s100 += (v100 - s100) / 2;

    char txt[8];
    int t = 0;
    if (!ok) snprintf(txt, sizeof(txt), "--");
    else
    {
        t = COERCE((s100 >= 0 ? s100 + 5 : s100 - 5) / 10, -99, 99);   /* tenths, rounded */
        snprintf(txt, sizeof(txt), "%s%d.%d", t > 0 ? "+" : t < 0 ? "-" : "", ABS(t) / 10, ABS(t) % 10);
    }

    /* V10 style A, like the graphs: no border; the reading on the see-through box, and clipping as
     * the same small red / green / blue dots in the top-right corner (a -3..+3 scale was tried and
     * removed). */
    int fnt = FONT(FONT_MED, COLOR_WHITE, COLOR_BG);
    int tw = bmp_string_width(fnt, "-0.0");
    /* at raw clipping (+2.5: the top of the scale) a "+" follows the number, "+2.5+": the light
     * may be any amount brighter.  Its slot is always kept, so the digits do not move. */
    int pw = bmp_string_width(fnt, "+");
    int over = ok && t >= (SM_GREY_X100 + 5) / 10;
    int dots_w = 3 * (2 * MONITOR_CLIP_R + 3) + 3;
    int bw = 6 + tw + pw + 6 + dots_w;
    int bh = font_med.height + 4;
    int bx = xcb - bw / 2, by = ycb + SM_HALF + 6;

    if (sm_drawn && (xcb != sm_sx || ycb != sm_sy || bw != sm_bw)) spotmeter_slim_hide();
    sm_sx = xcb; sm_sy = ycb; sm_bx = bx; sm_by = by; sm_bw = bw; sm_bh = bh;

    bmp_draw_rect(COLOR_WHITE, xcb - SM_HALF, ycb - SM_HALF, 2 * SM_HALF, 2 * SM_HALF);
    bmp_fill(COLOR_BG, bx, by, bw, bh);
    bmp_printf(fnt, bx + 6 + tw - bmp_string_width(fnt, txt), by + 2, "%s", txt);   /* right-aligned digits */
    if (over)
        bmp_printf(fnt, bx + 6 + tw, by + 2, "+");

    monitoring_clip_corner(bx + bw, by, clip & 1, clip & 2, clip & 4);
    sm_drawn = 1;
}
#endif

static int spot_prev_xcb = 0;
static int spot_prev_ycb = 0;
static int spotmeter_dirty = 0;

// will be called from prop_handler PROP_LV_AFFRAME
// no BMP_LOCK here, please
void
spotmeter_erase()
{
#ifdef CONFIG_SLIM_MENUS
    return;     /* the raw Spot Meter moves itself to the new focus point at its next reading */
#endif
    if (!spotmeter_dirty) return;
    spotmeter_dirty = 0;

    int xcb = spot_prev_xcb;
    int ycb = spot_prev_ycb;
    int dx = spotmeter_formula == 2 ? 52 : (spotmeter_formula == SPTMTR_F_RGB_PERCENT ? 80: 26); 
    int y0 = -13;
    uint32_t* M = (uint32_t*)get_bvram_mirror();
    uint32_t* B = (uint32_t*)bmp_vram();
    for(int y = (ycb&~1) + y0 ; y <= (ycb&~1) + 36 ; y++ )
    {
        for(int x = xcb - dx ; x <= xcb + dx ; x+=4 )
        {
            uint8_t* m = (uint8_t*)(&(M[BM(x,y)/4])); //32bit to 8bit 
            if (*m == 0x80) *m = 0;
            m++;
            if (*m == 0x80) *m = 0;
            m++;
            if (*m == 0x80) *m = 0;
            m++;
            if (*m == 0x80) *m = 0;
            B[BM(x,y)/4] = 0;
        }
    }
}

/* spotmeter position in QR mode */
/* (in LiveView it's linked to focus box, but in QR we can't always move the LV box) */
static int spotmeter_playback_offset_x = 0;
static int spotmeter_playback_offset_y = 0;

static void spotmeter_step()
{
#ifdef CONFIG_SLIM_MENUS
    spotmeter_slim_step();
    return;
#endif
    if (gui_menu_shown()) return;
    if (!get_global_draw()) return;
    if (digic_zoom_overlay_enabled()) return; // incorrect readings
    //~ if (!lv) return;
    if (!PLAY_OR_QR_MODE)
    {
        if (!lv_luma_is_accurate()) return;
    }
    struct vram_info *  vram = get_yuv422_vram();

    if( !vram->vram )
        return;

    if (!PLAY_OR_QR_MODE)
        spotmeter_erase();
    
    const uint16_t*     vr = (uint16_t*) vram->vram;
    const unsigned      width = vram->width;
    //~ const unsigned      pitch = vram->pitch;
    //~ const unsigned      height = vram->height;
    const unsigned      dxb = spotmeter_size;
    //unsigned        sum = 0;
    int                 x, y;

    int xcb = os.x0 + os.x_ex/2;
    int ycb = os.y0 + os.y_ex/2;
    
    if (spotmeter_position == 1) // AF frame
    {
        int aff_x0 = 360;
        int aff_y0 = 240;
        if (lv)
        {
            if (lv_dispsize == 1)
                get_afframe_pos(720, 480, &aff_x0, &aff_y0);
        }
        else
        {
            spotmeter_playback_offset_x = COERCE(spotmeter_playback_offset_x, -300, 300);
            spotmeter_playback_offset_y = COERCE(spotmeter_playback_offset_y, -200, 200);
            aff_x0 = 360 + spotmeter_playback_offset_x;
            aff_y0 = 240 + spotmeter_playback_offset_y;
        }
        xcb = N2BM_X(aff_x0);
        ycb = N2BM_Y(aff_y0);
        xcb = COERCE(xcb, os.x0 + 50, os.x_max - 50);
        ycb = COERCE(ycb, os.y0 + 50, os.y_max - 50);
    }
    
    // save coords, so we know where to erase the spotmeter from
    spot_prev_xcb = xcb;
    spot_prev_ycb = ycb;
    spotmeter_dirty = 1;
    
    int xcl = BM2LV_X(xcb);
    int ycl = BM2LV_Y(ycb);
    int dxl = BM2LV_DX(dxb);
    
    unsigned sy = 0;
    int32_t su = 0, sv = 0; // Y is unsigned, U and V are signed
    // Sum the values around the center
    for( y = ycl - dxl ; y <= ycl + dxl ; y++ )
    {
        for( x = xcl - dxl ; x <= xcl + dxl ; x++ )
        {
            uint16_t p = vr[ x + y * width ];
            sy += (p >> 8) & 0xFF;
            if (x % 2) sv += (int8_t)(p & 0x00FF); else su += (int8_t)(p & 0x00FF);
        }
    }

    const int two_dx1_plus1 = (2 * dxl + 1);
    const int val = (dxl + 1) * two_dx1_plus1;
    sy /= two_dx1_plus1 * two_dx1_plus1;
    su /= val;
    sv /= val;

    // Scale to 100%
    const unsigned      scaled = (101 * sy) >> 8;

    #ifdef FEATURE_RAW_SPOTMETER
    int raw_luma = 0;
    int raw_ev = 0;
    if (can_use_raw_overlays() && raw_update_params())
    {
        const int xcr = BM2RAW_X(xcb);
        const int ycr = BM2RAW_Y(ycb);
        const int dxr = BM2RAW_DX(dxb);

        raw_luma = 0;
        int raw_count = 0;
        for( y = ycr - dxr ; y <= ycr + dxr ; y++ )
        {
            if (y < raw_info.active_area.y1 || y > raw_info.active_area.y2) continue;
            for( x = xcr - dxr ; x <= xcr + dxr ; x++ )
            {
                if (x < raw_info.active_area.x1 || x > raw_info.active_area.x2) continue;

                raw_luma += raw_get_pixel(x, y);
                raw_count++;
                
                /* define this to check if spotmeter reads from the right place;
                 * you should see some gibberish on raw zebras, right inside the spotmeter box */
                #ifdef RAW_SPOTMETER_TEST
                raw_set_pixel(raw_buf, x, y, rand());
                #endif
            }
        }
        if (!raw_count) return;
        raw_luma /= raw_count;
        raw_ev = (int) roundf(10.0 * raw_to_ev(raw_luma));
    }
    #endif
    
    // spotmeter color: 
    // black on transparent, if brightness > 60%
    // white on transparent, if brightness < 50%
    // previous value otherwise
    
    // if false color is active, draw white on semi-transparent gray

    // protect the surroundings from zebras
    #ifndef RAW_SPOTMETER_TEST
    uint32_t* M = (uint32_t*)get_bvram_mirror();
    uint32_t* B = (uint32_t*)bmp_vram();

    int dx = spotmeter_formula == 2 ? 52 : 26;
    int y0 = arrow_keys_shortcuts_active() ? (int)(36 - font_med.height) : (int)(-13);
    for( y = (ycb&~1) + y0 ; y <= (ycb&~1) + 36 ; y++ )
    {
        for( x = xcb - dx ; x <= xcb + dx ; x+=4 )
        {
            uint8_t* m = (uint8_t*)(&(M[BM(x,y)/4])); //32bit to 8bit 
            if (!(*m & 0x80)) *m = 0x80;
            m++;
            if (!(*m & 0x80)) *m = 0x80;
            m++;
            if (!(*m & 0x80)) *m = 0x80;
            m++;
            if (!(*m & 0x80)) *m = 0x80;
            B[BM(x,y)/4] = 0;
        }
    }
    #endif
    
    static int fg = 0;
    if (scaled > 60) fg = COLOR_BLACK;
    if (scaled < 50 || falsecolor_draw) fg = COLOR_WHITE;
    int bg = fg == COLOR_BLACK ? COLOR_WHITE : COLOR_BLACK;
    int fnt = FONT(SHADOW_FONT(FONT_MED), fg, bg);

    if (!arrow_keys_shortcuts_active())
    {
        bmp_draw_rect(COLOR_WHITE, xcb - dxb, ycb - dxb, 2*dxb+1, 2*dxb+1);
        bmp_draw_rect(COLOR_BLACK, xcb - dxb + 1, ycb - dxb + 1, 2*dxb+1-2, 2*dxb+1-2);
    }
    ycb += dxb + 20;
    ycb -= font_med.height/2;

    #ifdef FEATURE_RAW_SPOTMETER
    if (spotmeter_formula == 3)
    {
        if (can_use_raw_overlays())
        {
            bmp_printf(
                fnt | FONT_ALIGN_CENTER,
                xcb, ycb, 
                "-%d.%d EV",
                -raw_ev/10, 
                -raw_ev%10
            );
        }
        else // will fall back to percent if no raw data is available
        {
            goto fallback_from_raw;
        }
    }
    #endif
    
    if (spotmeter_formula <= 1)
    {
#ifdef FEATURE_RAW_SPOTMETER
fallback_from_raw:
#endif
        bmp_printf(
            fnt | FONT_ALIGN_CENTER,
            xcb, ycb, 
            "%3d%s",
            spotmeter_formula == 1 ? sy : scaled,
            spotmeter_formula == 1 ? "" : "%"
        );
    }
    else if (spotmeter_formula == 2)
    {
        int uyvy = UYVY_PACK(su,sy,sv,sy);
        int R,G,B,Y;
        COMPUTE_UYVY2YRGB(uyvy, Y, R, G, B);
        bmp_printf(
            fnt | FONT_ALIGN_CENTER,
            xcb, ycb, 
            "#%02x%02x%02x",
            R,G,B
        );
    }
    else if (spotmeter_formula == SPTMTR_F_RGB_PERCENT)
    {
        int uyvy = UYVY_PACK(su,sy,sv,sy);
        int R,G,B,Y;
        COMPUTE_UYVY2YRGB(uyvy, Y, R, G, B);
        bmp_printf(
            fnt | FONT_ALIGN_CENTER,
            xcb, ycb, 
            "%3d%s%3d%s%3d%s",
            R*100/255,"%", G*100/255, "%", B*100/255, "%"
        );
    }
}

#endif

#ifdef FEATURE_GHOST_IMAGE

static MENU_UPDATE_FUNC(transparent_overlay_display)
{
    if (transparent_overlay && (transparent_overlay_offx || transparent_overlay_offy))
        MENU_SET_VALUE(
            "ON, dx=%d, dy=%d", 
            transparent_overlay_offx, 
            transparent_overlay_offy
        );
    transparent_overlay_hidden = 0;
}

static void transparent_overlay_offset(int dx, int dy)
{
    transparent_overlay_offx = COERCE((int)transparent_overlay_offx + dx, -650, 650);
    transparent_overlay_offy = COERCE((int)transparent_overlay_offy + dy, -400, 400);
    transparent_overlay_hidden = 0;
    redraw();
}

static void transparent_overlay_center_or_toggle()
{
    if (transparent_overlay_offx || transparent_overlay_offy) // if off-center, just center it
    {
        transparent_overlay_offset_clear(0, 0);
        transparent_overlay_offset(0, 0);
    }
    else // if centered, hide it or show it back
    {
        transparent_overlay_hidden = !transparent_overlay_hidden;
        redraw();
    }
}

static void transparent_overlay_offset_clear(void* priv, int delta)
{
    transparent_overlay_offx = transparent_overlay_offy = 0;
}

int handle_transparent_overlay(struct event * event)
{
    if (transparent_overlay && event->param == BGMT_LV && PLAY_OR_QR_MODE)
    {
        schedule_transparent_overlay();
        return 0;
    }

    if (!get_global_draw()) return 1;

    if (transparent_overlay && liveview_display_idle() && !gui_menu_shown())
    {
        if (event->param == BGMT_PRESS_UP)
        {
            transparent_overlay_offset(0, -40);
            return 0;
        }
        if (event->param == BGMT_PRESS_DOWN)
        {
            transparent_overlay_offset(0, 40);
            return 0;
        }
        if (event->param == BGMT_PRESS_LEFT)
        {
            transparent_overlay_offset(-40, 0);
            return 0;
        }
        if (event->param == BGMT_PRESS_RIGHT)
        {
            transparent_overlay_offset(40, 0);
            return 0;
        }
        #if defined(BGMT_JOY_CENTER)
        if (event->param == BGMT_JOY_CENTER)
#else
        if (event->param == BGMT_PRESS_SET)
        #endif
        {
            transparent_overlay_center_or_toggle();
            return 0;
        }
    }
    return 1;
}
#endif

static CONFIG_INT("electronic.level", electronic_level, 0);

struct menu_entry zebra_menus[] = {
    #ifdef FEATURE_GLOBAL_DRAW
#ifndef CONFIG_SLIM_MENUS
    {
        .name = "Overlays",
        .priv       = &global_draw,
        #ifdef FEATURE_OVERLAYS_IN_PLAYBACK_MODE
        .max = 3,
#else
        .max = 1,
        #endif
        .select_Q   = toggle_disp_mode_menu,
        .update    = global_draw_display,
        .icon_type = IT_DICE_OFF,
        .choices = (const char *[]) {"OFF", "LiveView", "QuickReview", "ON, all modes"},
        .help = "Enable/disable ML overlay graphics (zebra, cropmarks...)",
        //.essential = FOR_LIVEVIEW,
    },
#endif
    #endif

    #ifdef FEATURE_FOCUS_PEAK_DISP_FILTER
        #ifndef FEATURE_FOCUS_PEAK
        #error This requires FEATURE_FOCUS_PEAK.
        #endif
    #endif

#ifdef FEATURE_FOCUS_PEAK
#ifdef CONFIG_SLIM_MENUS
    {
        .name = "Focus Assist",
        .priv           = &focus_assist_mode,
        .select         = slim_focus_assist_select,
        .min            = 0,
        .max            = FOCUS_ASSIST_LAST,
        .icon_type = IT_DICE,
        .choices = CHOICES("OFF", "Sharper Image (LCD only)", "Edge Detect (LCD only)", "Boxes (Tripod)", "Boxes (Handheld)", "Face Focus"),
        .edit_mode = EM_INLINE_ADJUST,
        .help = "Preview assistance; does not affect the recording.",
        .help2 = "Boxes: Tripod for focus pulls, Handheld for moving shots. Face Focus: green on the eyes.",
        .depends_on = DEP_LIVEVIEW,
    },
#else
    {
        .name = "Focus Peaking",
        .priv           = &focus_peaking,
        .update         = focus_peaking_display,
        .max = 1,
        .help = "Show which parts of the image are in focus.",
        .submenu_width = 650,
        .depends_on = DEP_GLOBAL_DRAW,
        .children =  (struct menu_entry[]) {
            {
                .name = "Filter bias", 
                .priv = &focus_peaking_filter_edges,
                .max = 2,
                .choices = (const char *[]) {"Strong edges", "Balanced", "Fine details"},
                .help  = "Fine-tune the focus detection algorithm:",
                .help2 = "Strong edges: looks for edges, works best in low light.\n"
                         "Balanced: tries to cover both strong edges and fine details.\n"
                         "Fine details: looks for microcontrast. Needs lots of light.\n",
                .icon_type = IT_DICE
            },
            /*
            {
                .name = "Method",
                .priv = &focus_peaking_method, 
                .max = 1,
                .choices = (const char *[]) {"1st deriv.", "2nd deriv.", "Nyquist H"},
                .help = "Contrast detection method. 2: more accurate, 1: less noisy.",
            },*/
            #ifdef FEATURE_FOCUS_PEAK_DISP_FILTER
                #ifndef CONFIG_DISPLAY_FILTERS
                #error This requires CONFIG_DISPLAY_FILTERS.
                #endif
            {
                .name = "Display type",
                .priv = &focus_peaking_disp, 
                .max = 4,
                .choices = (const char *[]) {"Blinking dots", "Fine dots", "Alpha blend", "Sharpness", "Raw"},
                .help = "How to display peaking. Alpha looks nicer, but image lags.",
            },
            #endif
            {
                .name = "Threshold", 
                .priv = &focus_peaking_pthr,
                .select = focus_peaking_adjust_thr,
                .max    = 50,
                .icon_type = IT_PERCENT_LOG,
                .unit = UNIT_PERCENT_x10,
                .help = "How many pixels are considered in focus (percentage).",
            },
            {
                .name = "Color", 
                .priv = &focus_peaking_color,
                .max = 7,
                .choices = (const char *[]) {"Red", "Green", "Blue", "Cyan", "Magenta", "Yellow", "Global Focus", "Local Focus"},
                .help = "Focus peaking color (fixed or color coding).",
                .icon_type = IT_DICE,
            },
            {
                .name = "Grayscale image", 
                .priv = &focus_peaking_grayscale,
                .max = 1,
                .help = "Display Live View image in grayscale.",
            },
            MENU_EOL
        },
    },
#endif
    #endif
    #ifdef FEATURE_HISTOGRAM
#ifdef CONFIG_SLIM_MENUS
    {
        .name = "Histogram",
        .priv       = &hist_draw,
        .select     = hist_slim_select,
        .max = MONITOR_PERFORMANCE,
        .icon_type = IT_DICE,
        .choices = CHOICES("OFF", "ON"),
        .update     = monitoring_mode_display,
        .edit_mode = EM_INLINE_ADJUST,
        .help = "Raw brightness histogram. ON with an arrow: the corner it sits in.",
        .help2 = "Left/Right: OFF, then each free corner of the frame.",
    },
#else
    {
        .name = "Histogram",
        .priv       = &hist_draw,
        .max = 1,
        .update = hist_print,
        .help = "Exposure aid: shows the distribution of brightness levels.",
        .depends_on = DEP_GLOBAL_DRAW | DEP_EXPSIM,
        .submenu_width = 700,
        .children =  (struct menu_entry[]) {
            {
                .name = "Histogram type",
                .priv = &hist_type,
                .update = raw_histo_update,
                #ifdef FEATURE_RAW_HISTOGRAM
                .max = 3,
#else
                .max = 1,
                #endif
                .choices = (const char *[]) {
                    "YUV-based, Luma",
                    "YUV-based, RGB",
                    "RAW-based (RGB)",
                    "RAW HistoBar (MAX)",
                },
                .icon_type = IT_DICE,
                .help  = "Choose between YUV-based (JPG) or RAW-based histogram.",
                .help2 = "If RAW data is not available, it will fall back to YUV-based.",
            },
            #ifdef FEATURE_RAW_HISTOGRAM
            {
                .name = "RAW EV indicator",
                .priv = &hist_meter,
                .max = 2,
                .choices = CHOICES("OFF", "Dynamic Range", "ETTR hint"),
                .help = "Choose an EV image indicator to display on the histogram.",
                .help2 = 
                    " \n"
                    "Display the dynamic range at current ISO, from noise stdev.\n"
                    "Show how many stops you can push the exposure to the right.\n"
            },
            #endif
            {
                .name = "Scaling",
                .priv = &hist_log, 
                .max = 1,
                .choices = (const char *[]) {"Linear", "Log"},
                .help = "Linear or logarithmic histogram.",
                .icon_type = IT_DICE,
            },
            {
                .name = "Clip warning",
                .priv = &hist_warn, 
                .max = 1,
                .help = "Display warning dots when one color channel is clipped.",
                .help2 = "Numbers represent the percentage of pixels clipped.",
            },
            MENU_EOL
        },
    },
#endif
    #endif
    #ifdef FEATURE_SPOTMETER
#ifdef CONFIG_SLIM_MENUS
    {
        .name = "Spot Meter",
        .priv           = &spotmeter_draw,
        .max = 1,
        .icon_type = IT_BOOL,
        .choices = CHOICES("OFF", "ON"),
        .edit_mode = EM_INLINE_ADJUST,
        .help = "Raw stops from middle gray at the focus point (0.0 = gray; dots = clipped).",
        .help2 = "Left/Right turns it ON or OFF.",
    },
#else
    {
        .name = "Spot Meter",
        .priv           = &spotmeter_draw,
        .max = 1,
        .update        = spotmeter_menu_display,
        .help = "Exposure aid: display brightness from a small spot.",
        .depends_on = DEP_GLOBAL_DRAW | DEP_EXPSIM,
        .children =  (struct menu_entry[]) {
            {
                .name = "Spot Meter Unit",
                .priv = &spotmeter_formula, 
                #ifdef FEATURE_RAW_SPOTMETER
                .max = 4,
#else
                .max = 3,
                #endif
                .choices = (const char *[]) {"Percent", "0..255", "RGB (HTML)", "RAW (EV)", "RGB (Percent)"},
                .icon_type = IT_DICE,
                .help = "Measurement unit for brightness level(s).",
                .help2 =
                    "Percentage of overall brightness level.\n"
                    "8 bit RGB level.\n"
                    "HTML like color codes.\n"
                    "Negative value from clipping, in EV (RAW).\n"
                    "RGB color in Percentage.\n"
            },
            {
                .name = "Spot Position",
                .priv = &spotmeter_position, 
                .max = 1,
                .choices = (const char *[]) {"Center", "Focus box"},
                .icon_type = IT_DICE,
                .help = "Spot Meter position: center or linked to focus box.",
            },
            MENU_EOL
        }
    },
#endif
    #endif
    #ifdef FEATURE_FALSE_COLOR
#ifdef CONFIG_SLIM_MENUS
    {
        /* V10: False Color removed from Slim (it reads Canon's processed preview, not the raw,
         * so it cannot be trusted for raw exposure, like the zebras).  Kept hidden so nothing
         * can turn it on. */
        .name = "False Color",
        .shidden    = 1,
        .priv       = &falsecolor_draw,
        .max = 1,
        .icon_type = IT_BOOL,
        .choices = CHOICES("OFF", "ON"),
        .edit_mode = EM_INLINE_ADJUST,
        .help = "Exposure aid: each brightness level gets its own color.",
        .help2 = "Left/Right turns it ON or OFF.",
    },
#else
    {
        .name = "False color",
        .priv       = &falsecolor_draw,
        .update     = falsecolor_display,
        .max = 1,
        .submenu_width = 700,
        .submenu_height = 160,
        .help = "Exposure aid: each brightness level gets its own color.",
        .depends_on = DEP_GLOBAL_DRAW | DEP_EXPSIM,
        .children =  (struct menu_entry[]) {
            {
                .name = "Palette      ",
                .priv = &falsecolor_palette,
                .max = 5,
                .icon_type = IT_DICE,
                .choices = CHOICES("Marshall", "SmallHD", "50-55%", "67-72%", "Banding detection", "GreenScreen"),
                .update = falsecolor_display_palette,
                .help = "False color palettes for exposure, banding, green screen...",
            },
            MENU_EOL
        }
    },
#endif
    #endif
    #ifdef FEATURE_WAVEFORM
#ifdef CONFIG_SLIM_MENUS
    {
        .name = "Waveform",
        .priv       = &waveform_draw,
        .select     = wf_slim_select,
        .max = MONITOR_PERFORMANCE,
        .icon_type = IT_DICE,
        .choices = CHOICES("OFF", "ON"),
        .update     = monitoring_mode_display,
        .edit_mode = EM_INLINE_ADJUST,
        .help = "Raw brightness waveform. ON with an arrow: the corner it sits in.",
        .help2 = "Left/Right: OFF, then each free corner of the frame.",
    },
#else
    {
        .name = "Waveform",
        .priv       = &waveform_draw,
        .update = waveform_print,
        .max = 1,
        .help = "Exposure aid: useful for checking overall brightness.",
        .depends_on = DEP_GLOBAL_DRAW | DEP_EXPSIM,
        .children =  (struct menu_entry[]) {
            {
                .name = "Waveform Size",
                .priv = &waveform_size, 
                .max = 2,
                .choices = (const char *[]) {"Small", "Large", "FullScreen"},
                .icon_type = IT_SIZE,
                .help = "Waveform size: Small / Large / FullScreen.",
            },
            MENU_EOL
        },
        //.essential = FOR_LIVEVIEW | FOR_PLAYBACK,
    },
#endif
    #endif
    #ifdef FEATURE_ZEBRA
#ifdef CONFIG_SLIM_MENUS
    {
        /* V10: no Zebras row (not reliable for RAW exposure; the clip dots
         * and the waveform are).  Kept hidden so nothing can turn it on. */
        .name = "Zebras",
        .shidden    = 1,
        .priv       = &zebra_draw,
        .max = ZEBRA_MODE_MAX,
        .icon_type = IT_DICE,
        .choices = CHOICES("OFF", "Over", "Over+Under"),
        .update     = zebra_slim_mode_display,
        .edit_mode = EM_INLINE_ADJUST,
        .help = "Raw zebras for clipped highlights and dark shadows.",
        .help2 = "Over+Under adds dark-blue pixels at the 0 EV noise floor.",
    },
#else
    {
        .name = "Zebras",
        .priv       = &zebra_draw,
        .update     = zebra_draw_display,
        .max = 1,
        .help = "Zebra stripes: show overexposed or underexposed areas.",
        .depends_on = DEP_GLOBAL_DRAW | DEP_EXPSIM,
        .children =  (struct menu_entry[]) {
            {
                .name = "Color Space",
                .priv = &zebra_colorspace, 
                #ifdef FEATURE_ZEBRA_FAST
                .max = 2,
#else
                .max = 1,
                #endif
                .choices = (const char *[]) {"Luma", "RGB", "Luma Fast"},
                .icon_type = IT_DICE,
                .update = zebra_param_not_used_for_raw,
                .help = "Luma: red/blue. RGB: show color of the clipped channel(s).",
            },
            {
                .name = "Underexposure",
                .priv = &zebra_level_lo, 
                .min = 0,
                .max = 20,
                .icon_type = IT_PERCENT_OFF,
                .update = zebra_level_display,
                .help = "Underexposure threshold.",
            },
            {
                .name = "Overexposure", 
                .priv = &zebra_level_hi,
                .min = 70,
                .max = 101,
                .icon_type = IT_PERCENT_OFF,
                .update = zebra_level_display,
                .help = "Overexposure threshold.",
            },
            #ifdef CONFIG_MOVIE
            {
                .name = "When recording", 
                .priv = &zebra_rec,
                .max = 1,
                .choices = (const char *[]) {"Hide", "Show"},
                .help = "You can hide zebras when recording.",
            },
            #endif
            #ifdef FEATURE_RAW_ZEBRAS
            {
                .name = "Use RAW zebras",
                .priv = &raw_zebra_enable,
                .max = 2,
                .update = raw_zebra_update,
                .choices = (const char *[]) {"OFF", "Always", "Photo only"},
                .help = "Use RAW zebras if possible.",
            },
            {
                .name = "Raw zebra underexposure",
                .priv = &zebra_raw_underexposure,
                .max = 5,
                .choices = (const char *[]) {"OFF", "0 EV", "1 EV", "2 EV", "3 EV", "4 EV"},
                .help = "RAW zebra underexposure threshold",
                .help2 = "(in EVs above the noise floor)"
            },
            #endif
            MENU_EOL
        },
    },
#endif
    #endif
    /* Slim (V10): no Cropmarks row in Monitoring; the film frame stays. */
    #if defined(FEATURE_CROPMARKS) && !defined(CONFIG_SLIM_MENUS)
    MENU_PLACEHOLDER("Cropmarks"),
    #endif
    #ifdef CONFIG_SLIM_MENUS
    MENU_PLACEHOLDER("B&W Preview"),
    #endif
    #ifdef FEATURE_FOCUS_PEAK
#if 0   /* Slim (V10): LUT Preview removed from Monitoring (session-only, so it stays off) */
    {
        .name = "LUT Preview",
        .priv = &lut_preview,
        .select = lut_preview_toggle,
        .update = lut_preview_menu_update,
        .max = 5,
        /* Filenames are populated dynamically, so menu auto-detection cannot
         * infer a dice control from .choices. Without this, value 0 is
         * misclassified as a disabled percentage row. */
        .icon_type = IT_DICE,
        .edit_mode = EM_INLINE_ADJUST,
        .help = "A 3D LUT on the preview only; the recording is unchanged.",
        .help2 = "Copy up to 5 .cube LUTs to ML/LUTS on the card; pick one with Left/Right.",
        .depends_on = DEP_LIVEVIEW,
    },
#endif
    #endif
    #ifdef FEATURE_MAGIC_ZOOM
#ifndef CONFIG_SLIM_MENUS
    {
        .name = "Focus Magnifier",
        .priv = &zoom_overlay_enabled,
        .update = zoom_overlay_display,
        .min = 0,
        .max = 1,
        .help = "Zoom box for checking focus. Can be used while recording.",
        .submenu_width = 650,
        .depends_on = DEP_GLOBAL_DRAW | DEP_LIVEVIEW,
        .children =  (struct menu_entry[]) {
            {
                .name = "Trigger mode",
                .priv = &zoom_overlay_trigger_mode, 
                .min = 1,
                .max = 4,
                #ifdef CONFIG_ZOOM_BTN_NOT_WORKING_WHILE_RECORDING
                .choices = (const char *[]) {"HalfShutter", "Focus Ring", "FocusR+HalfS", "Always On"},
                .help = "Trigger the Focus Magnifier by focus ring or half-shutter.",
#else
                .choices = (const char *[]) {"Zoom.REC", "Focus+ZREC", "ZoomIn (+)", "Always On"},
                .help = "Zoom when recording / trigger from focus ring / Zoom button",
                #endif
            },
            {
                .name = "Size", 
                .priv = &zoom_overlay_size,
                #ifdef FEATURE_MAGIC_ZOOM_FULL_SCREEN // most new cameras can do fullscreen :)
                .max = 3,
                .help = "Size of zoom box (small / medium / large / full screen).",
#else
                .max = 2,
                .help = "Size of zoom box (small / medium / large).",
                #endif
                .choices = (const char *[]) {"Small", "Medium", "Large", "FullScreen"},
                .icon_type = IT_SIZE,
            },
            {
                .name = "Position", 
                .priv = &zoom_overlay_pos,
                .max = 4,
                .choices = (const char *[]) {"Focus box", "Top-Left", "Top-Right", "Bottom-Right", "Bottom-Left"},
                .icon_type = IT_DICE,
                .help = "Position of zoom box (fixed or linked to focus box).",
            },
            {
                .name = "Magnification", 
                .priv = &zoom_overlay_x,
                .max = 2,
                .choices = (const char *[]) {"1:1", "2:1", "3:1", "4:1"},
                .icon_type = IT_SIZE,
                .help = "1:1 displays recorded pixels, 2:1 displays them doubled.",
            },
            #ifdef CONFIG_LV_FOCUS_INFO
            {
                .name = "Focus confirm", 
                .priv = &zoom_overlay_split,
                .max = 2,
                .choices = (const char *[]) {"Green Bars", "SplitScreen", "SS ZeroCross"},
                .icon_type = IT_DICE,
                .help = "How to show focus confirmation (green bars / split screen).",
            },
            #endif
            /*{
                .name = "Look-up Table", 
                .priv = &zoom_overlay_lut,
                .max = 1,
                .choices = (const char *[]) {"OFF", "CineStyle"},
                .help = "LUT for increasing contrast in the zoom box.",
            },*/
            MENU_EOL
        },
    },
#endif
    #endif
    #ifdef FEATURE_GHOST_IMAGE
        #ifndef FEATURE_CROPMARKS
        #error This requires FEATURE_CROPMARKS.
        #endif
#ifdef CONFIG_SLIM_MENUS
    /* V10: Image Overlay hidden (choosing the image needs an LV button the EOS M does not have) */
#else
    {
        .name = "Image Overlay",
        .priv = &transparent_overlay, 
        .update = transparent_overlay_display, 
        .max = 1,
        .help = "Shows a saved image over Live View, for matching a framing.",
        .depends_on = DEP_GLOBAL_DRAW,
        .works_best_in = DEP_LIVEVIEW, // it will actually go into LV if it's not
        .children =  (struct menu_entry[]) {
            {
                .name = "Auto-update",
                .priv = &transparent_overlay_auto_update, 
                .max = 1,
                .help = "Update the overlay whenever you take a picture.",
            },
            MENU_EOL
        }
    },
#endif
    #endif
    MENU_PLACEHOLDER("Vectorscope"),
    #ifdef FEATURE_LEVEL_INDICATOR
    {
        .name = "Level Indicator", 
        .priv = &electronic_level, 
        .max  = 1, 
        .icon_type = IT_BOOL,
#ifdef CONFIG_SLIM_MENUS
        .choices = CHOICES("OFF", "ON"),
        .edit_mode = EM_INLINE_ADJUST,
        .help2 = "Left/Right turns it ON or OFF.",
#else
        .depends_on = DEP_GLOBAL_DRAW,
#endif
        .help = "Electronic level, in 0.5-degree steps.",
    },
    #endif
};

static struct menu_entry livev_dbg_menus[] = {
    #ifdef FEATURE_SHOW_OVERLAY_FPS
    {
        .name = "Show Overlay FPS",
        .priv = &show_lv_fps, 
        .max = 1,
        .help = "Show the frame rate of overlay loop (zebras, peaking...)"
    },
    #endif
};

#ifdef FEATURE_LV_DISPLAY_PRESETS
struct menu_entry livev_cfg_menus[] = {
    {
        .name = "LV Display Presets",
        .priv       = &disp_profiles_0,
        .max        = 3,
        .choices    = (const char *[]) {"OFF (1)", "2", "3", "4"},
        .icon_type  = IT_DICE_OFF,
        .help = "Num. of LV display presets. Switch with " INFO_BTN_NAME " or from LiveV.",
        .depends_on = DEP_LIVEVIEW,
    },
};
#endif

/*
void copy_zebras_from_mirror()
{
    uint32_t* B = (uint32_t*)bmp_vram();
    uint32_t* M = (uint32_t*)get_bvram_mirror();
    ASSERT(B);
    ASSERT(M);
    get_yuv422_vram();
    for (int i = os.y0; i < os.y_max; i++)
    {
        for (int j = os.x0; j < os.x_max; j+=4)
        {
            uint32_t p = B[BM(j,i)/4];
            uint32_t m = M[BM(j,i)/4];
            if (p != 0) continue;
            B[BM(j,i)/4] = m & ~0x80808080;
        }
    }
}

void clear_zebras_from_mirror()
{
    uint8_t* M = (uint8_t*)get_bvram_mirror();
    get_yuv422_vram();
    for (int i = os.y0; i < os.y_max; i++)
    {
        for (int j = os.x0; j < os.x_max; j++)
        {
            uint8_t m = M[BM(j,i)];
            if (m & 0x80) continue;
            M[BM(j,i)] = 0;
        }
    }
}
*/

#ifdef FEATURE_OVERLAYS_IN_PLAYBACK_MODE
static void trigger_zebras_for_qr()
{
    fake_simple_button(MLEV_TRIGGER_ZEBRAS_FOR_PLAYBACK);
}
#endif

PROP_HANDLER(PROP_GUI_STATE)
{
    bmp_draw_request_stop(); // abort drawing any slow cropmarks

    lv_paused = 0;
    
#ifdef FEATURE_OVERLAYS_IN_PLAYBACK_MODE
    if (ZEBRAS_IN_QUICKREVIEW && buf[0] == GUISTATE_QR)
        trigger_zebras_for_qr();
#endif

#ifdef FEATURE_GHOST_IMAGE
    if (transparent_overlay && transparent_overlay_auto_update && buf[0] == GUISTATE_QR)
    {
        fake_simple_button(BGMT_LV); // update ghost image
    }
#endif
}

#ifdef FEATURE_MAGIC_ZOOM
static void zoom_overlay_toggle()
{
    zoom_overlay_triggered_by_zoom_btn = !zoom_overlay_triggered_by_zoom_btn;
    if (!zoom_overlay_triggered_by_zoom_btn)
    {
        zoom_overlay_triggered_by_focus_ring_countdown = 0;
    }
}

int handle_zoom_overlay(struct event * event)
{
    if (gui_menu_shown()) return 1;
    if (!lv) return 1;
    if (!get_global_draw()) return 1;

#ifdef CONFIG_ZOOM_BTN_NOT_WORKING_WHILE_RECORDING
    if (event->param == BGMT_PRESS_HALFSHUTTER && get_zoom_overlay_trigger_by_halfshutter())
        zoom_overlay_toggle();
    if (is_zoom_overlay_triggered_by_zoom_btn() && !get_zoom_overlay_trigger_by_halfshutter())
        zoom_overlay_toggle();
#else

    // zoom in when recording => enable Magic Zoom 
    if (get_zoom_overlay_trigger_mode() && RECORDING_H264_STARTED && MVR_FRAME_NUMBER > 10 && event->param ==
        BGMT_UNPRESS_ZOOM_IN
    )
    {
        zoom_overlay_toggle();
        return 0;
    }

    // if magic zoom is enabled, Zoom In should always disable it 
    if (is_zoom_overlay_triggered_by_zoom_btn() && event->param == BGMT_PRESS_ZOOM_IN)
    {
        zoom_overlay_toggle();
        return 0;
    }
    
    if (get_zoom_overlay_trigger_mode() && lv_dispsize == 1 && event->param == BGMT_PRESS_ZOOM_IN)
    {
        #ifdef FEATURE_LCD_SENSOR_SHORTCUTS
        int lcd_sensor_trigger = (get_lcd_sensor_shortcuts() && display_sensor && DISPLAY_SENSOR_POWERED);
#else
        int lcd_sensor_trigger = 0;
        #endif
        // magic zoom toggled by sensor+zoom in (modes Zr and Zr+F)
        if (get_zoom_overlay_trigger_mode() < 3 && lcd_sensor_trigger)
        {
            zoom_overlay_toggle();
            return 0;
        }
        // (*): magic zoom toggled by zoom in, normal zoom by sensor+zoom in
        else if (get_zoom_overlay_trigger_mode() == MZ_TAKEOVER_ZOOM_IN_BTN && !get_halfshutter_pressed() && !lcd_sensor_trigger)
        {
            zoom_overlay_toggle();
            return 0;
        }
    }
#endif

    return 1;
}

void zoom_overlay_disable()
{
    zoom_overlay_triggered_by_zoom_btn = 0;
    zoom_overlay_triggered_by_focus_ring_countdown = 0;
}

void zoom_overlay_set_countdown(int x)
{
    zoom_overlay_triggered_by_focus_ring_countdown = x;
}

void digic_zoom_overlay_step(int force_off)
{
#ifdef FEATURE_MAGIC_ZOOM_FULL_SCREEN
    #ifndef CONFIG_CAN_REDIRECT_DISPLAY_BUFFER_EASILY
    #error This requires CONFIG_CAN_REDIRECT_DISPLAY_BUFFER_EASILY.
    #endif
    static int prev = 0;
    if (digic_zoom_overlay_enabled() && !force_off)
    {
        if (!prev) // first iteration after trigger
        {
            redraw();
        }
        else
        {
            // center of AF frame
            int aff_x0_lv, aff_y0_lv; 
            get_afframe_pos(720, 480, &aff_x0_lv, &aff_y0_lv); // Get the center of the AF frame in normalized coordinates

            // Translate it into LV coord space
            aff_x0_lv = N2LV_X(aff_x0_lv);
            aff_y0_lv = N2LV_Y(aff_y0_lv);

            // Translate it into HD coord space
            int aff_x0_hd = LV2HD_X(aff_x0_lv);
            int aff_y0_hd = LV2HD_Y(aff_y0_lv);
            
            // Find the top-left corner point in HD space
            int corner_x0 = COERCE(aff_x0_hd - vram_lv.width/2, 0, vram_hd.width - vram_lv.width);
            int corner_y0 = COERCE(aff_y0_hd - vram_lv.height/2, 0, vram_hd.height - vram_lv.height);

            // Compute offset for HD buffer
            int offset = corner_x0 * 2 + corner_y0 * vram_hd.pitch;

            // Redirect the display buffer to show the magnified area
            YUV422_LV_BUFFER_DISPLAY_ADDR = prev + offset;
            
            // and make sure the pitch is right
            EngDrvOut(0xc0f140e8, vram_hd.pitch - vram_lv.pitch);
        }
        
        prev = YUV422_HD_BUFFER_DMA_ADDR;
    }
    else
    {
        if (prev) 
        {
            EngDrvOut(0xc0f140e8, 0);
        }
        prev = 0;
    }
#endif
}

/**
 * Draw Magic Zoom overlay
 */
static void draw_zoom_overlay(int dirty)
{   
    if (zoom_overlay_size == 3) return; // fullscreen zoom done via digic
    
    //~ if (vram_width > 720) return;
    if (!lv) return;
    if (!get_global_draw()) return;
    //~ if (gui_menu_shown()) return;
    if (!bmp_is_on()) return;
    if (lv_dispsize > 5 || lv_dispsize < 1) return; // Magic Zoom will work in x1 and x5 modes
    //~ if (get_halfshutter_pressed() && clearscreen != 2) return;
    if (RECORDING_H264_STARTING) return;
    
    #ifndef CONFIG_LV_FOCUS_INFO
    zoom_overlay_split = 0; // 50D doesn't report focus
    #endif
    
    struct vram_info *  lv = get_yuv422_vram();
    struct vram_info *  hd = get_yuv422_hd_vram();

    if( !lv->vram ) return;
    if( !hd->vram ) return;
    if( !bmp_vram()) return;

    uint16_t*       lvr = (uint16_t*) lv->vram;
    uint16_t*       hdr = (uint16_t*) hd->vram;

    // select buffer where MZ should be written (camera-specific, guesswork)
#if defined(CONFIG_EOSM)
    #warning FIXME: this method uses busy waiting, which causes high CPU usage and overheating when using Magic Zoom
    void busy_vsync(int hd, int timeout_ms)
    {
        int timeout_us = timeout_ms * 1000;
        void* old = (void*)shamem_read(hd ? REG_EDMAC_WRITE_HD_ADDR : REG_EDMAC_WRITE_LV_ADDR);
        int t0 = GET_DIGIC_TIMER();
        while(1)
        {
            int t1 = GET_DIGIC_TIMER();
            int dt = MOD(t1 - t0, 1048576);
            void* new = (void*)shamem_read(hd ? REG_EDMAC_WRITE_HD_ADDR : REG_EDMAC_WRITE_LV_ADDR);
            if (old != new) break;
            if (dt > timeout_us)
                return;
            for (int i = 0; i < 100; i++) asm("nop"); // don't stress the digic too much
        }
    }
    lvr = (uint16_t*) shamem_read(REG_EDMAC_WRITE_LV_ADDR);
    busy_vsync(0, 20);
    #endif

    #if defined(CONFIG_DIGIC_V) && ! defined(CONFIG_EOSM)
    lvr = CACHEABLE(YUV422_LV_BUFFER_DISPLAY_ADDR);
    if (
        lvr != CACHEABLE(YUV422_LV_BUFFER_1) && 
        lvr != CACHEABLE(YUV422_LV_BUFFER_2) && 
        lvr != CACHEABLE(YUV422_LV_BUFFER_3) &&
        #ifdef YUV422_LV_BUFFER_4
        lvr != CACHEABLE(YUV422_LV_BUFFER_4) &&
        #endif
       1)
    {
        /* refuse to draw on invalid buffer addresses */
        return;
    }
    #endif
    
    if (!lvr) return;
    
    // center of AF frame
    int aff_x0_lv, aff_y0_lv; 
    get_afframe_pos(720, 480, &aff_x0_lv, &aff_y0_lv); // Get the center of the AF frame in normalized coordinates

    // Translate it into LV coord space
    aff_x0_lv = N2LV_X(aff_x0_lv);
    aff_y0_lv = N2LV_Y(aff_y0_lv);

    // Translate it into HD coord space
    int aff_x0_hd = LV2HD_X(aff_x0_lv);
    int aff_y0_hd = LV2HD_Y(aff_y0_lv);
    
    int W = 0, H = 0;
    
    switch(zoom_overlay_size)
    {
        case 0:
            W = os.x_ex / 5;
            H = os.y_ex / 4;
            break;
        case 1:
            W = os.x_ex / 3;
            H = os.y_ex * 2/5;
            break;
        case 2:
            W = os.x_ex/2;
            H = os.y_ex/2;
            break;
        case 3:
            W = os.x_ex;
            H = os.y_ex;
            break;
    }

    /* (W<<1) should be 64-bit aligned for memset64 */
    W &= ~3;

    // Magnification factor
    int X = zoom_overlay_x + 1;

    // Center of Magic Zoom box in the LV coordinate space
    int zb_x0_lv, zb_y0_lv; 

    switch(zoom_overlay_pos)
    {
        case 0: // AFF
            zb_x0_lv = aff_x0_lv;
            zb_y0_lv = aff_y0_lv;
            break;
        case 1: // NW
            zb_x0_lv = W/2 + 50;
            zb_y0_lv = H/2 + 50;
            break;
        case 2: // NE
            zb_x0_lv = BM2LV_X(os.x_max) - W/2 - 50;
            zb_y0_lv = H/2 + 50;
            break;
        case 3: // SE
            zb_x0_lv = BM2LV_X(os.x_max) - W/2 - 50;
            zb_y0_lv = BM2LV_Y(os.y_max) - H/2 - 50;
            break;
        case 4: // SV
            zb_x0_lv = W/2 + 50;
            zb_y0_lv = BM2LV_Y(os.y_max) - H/2 - 50;
            break;
        default:
            return;
    }
    //~ bmp_printf(FONT_LARGE, 50, 50, "%d,%d %d,%d", W, H, aff_x0_lv);

    if (zoom_overlay_pos)
    {
        int w = W * lv->width / hd->width;
        int h = H * lv->width / hd->width;

        w /= X;
        h /= X;
        w &= ~3;    /* (w<<1) should be 64-bit aligned for memset64 */
        const int val_in_coerce_w = aff_x0_lv - (w>>1);
        const int coerce_w = COERCE(val_in_coerce_w, 0, 720-w) & ~1;    /* should be 32-bit (2px) aligned for memset64 */
        const int val_in_coerce_h1 = aff_y0_lv - (h>>1);
        const int val_in_coerce_h2 = aff_y0_lv + (h>>1);

        memset64(lvr + coerce_w + COERCE(val_in_coerce_h1 - 2, 0, lv->height) * lv->width, MZ_BLACK, w<<1);
        memset64(lvr + coerce_w + COERCE(val_in_coerce_h1 - 1, 0, lv->height) * lv->width, MZ_WHITE, w<<1);
        memset64(lvr + coerce_w + COERCE(val_in_coerce_h2 + 1, 0, lv->height) * lv->width, MZ_WHITE, w<<1);
        memset64(lvr + coerce_w + COERCE(val_in_coerce_h2 + 2, 0, lv->height) * lv->width, MZ_BLACK, w<<1);
    }

    //~ draw_circle(x0,y0,45,COLOR_WHITE);
    int y;
    int x0c = COERCE(zb_x0_lv - (W>>1), 0, lv->width-W) & ~1;   /* should be 32-bit (2px) aligned for memset64 */
    int y0c = COERCE(zb_y0_lv - (H>>1), 0, lv->height-H);

    extern int focus_value;
    extern int focus_min_value;
    //~ bmp_printf(FONT_MED, 300, 100, "%d %d ", focus_value, focus_min_value);
    int rawoff = COERCE(80 - focus_value, 0, 100) >> 2;
    if (focus_min_value > 60) rawoff = 1; // out of focus?
    
    // reverse the sign of split when perfect focus is achieved
    static int rev = 0;
    static int poff = 0;
    if (rawoff != 0 && poff == 0) rev = !rev;
    poff = rawoff;
    if (zoom_overlay_split == 1 /* non zerocross */) rev = 0;

    uint16_t* d = lvr + x0c + (y0c + 2) * lv->width;
    uint16_t* s = hdr + (aff_y0_hd - (H/2/X)) * hd->width + (aff_x0_hd - (W/2/X));
    for (y = 2; y < H-2; y++)
    {
        int off = zoom_overlay_split ? (y < H/2 ? rawoff : -rawoff) : 0;
        if (rev) off = -off;
        {
            yuvcpy_main((uint32_t*)d, (uint32_t*)(s + off), W, X);
            d += lv->width;
        }
        if (y%X==0) s += hd->width;
    }


    memset64(lvr + x0c + COERCE(0   + y0c, 0, 720) * lv->width, rawoff ? MZ_BLACK : MZ_GREEN, W<<1);
    memset64(lvr + x0c + COERCE(1   + y0c, 0, 720) * lv->width, rawoff ? MZ_WHITE : MZ_GREEN, W<<1);
    if (!rawoff) {
        memset64(lvr + x0c + COERCE(-2  + y0c, 0, 720) * lv->width, MZ_GREEN, W<<1);
        memset64(lvr + x0c + COERCE(-1  + y0c, 0, 720) * lv->width, MZ_GREEN, W<<1);
        memset64(lvr + x0c + COERCE(H   + y0c, 0, 720) * lv->width, MZ_GREEN, W<<1);
        memset64(lvr + x0c + COERCE(H+1 + y0c, 0, 720) * lv->width, MZ_GREEN, W<<1);
    }
    memset64(lvr + x0c + COERCE(H-2 + y0c, 0, 720) * lv->width, rawoff ? MZ_WHITE : MZ_GREEN, W<<1);
    memset64(lvr + x0c + COERCE(H-1 + y0c, 0, 720) * lv->width, rawoff ? MZ_BLACK : MZ_GREEN, W<<1);

    if (dirty) bmp_fill(0, LV2BM_X(x0c), LV2BM_Y(y0c), LV2BM_DX(W), LV2BM_DY(H));
    //~ bmp_fill(rawoff ? COLOR_BLACK : COLOR_GREEN1, x0c, y0c, W, 1);
    //~ bmp_fill(rawoff ? COLOR_WHITE : COLOR_GREEN2, x0c+1, y0c, W, 1);
    //~ bmp_fill(rawoff ? COLOR_WHITE : COLOR_GREEN2, x0c, y0c + H - 1, W, 1);
    //~ bmp_fill(rawoff ? COLOR_BLACK : COLOR_GREEN1, x0c, y0c + H, W, 1);
}
#endif // FEATURE_MAGIC_ZOOM

/* Canon is showing a screen of its own on top of Live View (a dialog, its Q screen,
 * its menu ...), as opposed to plain Live View that is only paused or switching zoom. */
int liveview_canon_ui_open()
{
    struct gui_task * current = gui_task_list.current;
    struct dialog * dialog = current ? current->priv : 0;
    extern thunk LiveViewApp_handler;
#if defined(CONFIG_DIGIC_V)
    extern thunk LiveViewShutterApp_handler;
#endif
#if defined(CONFIG_LVAPP_HACK_RELOC)
    extern uintptr_t new_LiveViewApp_handler;
#endif
    int lv_app = dialog && (
        dialog->handler == (dialog_handler_t) &LiveViewApp_handler
#if defined(CONFIG_LVAPP_HACK_RELOC)
        || dialog->handler == (dialog_handler_t) new_LiveViewApp_handler
#endif
#if defined(CONFIG_DIGIC_V)
        || dialog->handler == (dialog_handler_t) &LiveViewShutterApp_handler
#endif
    );
    return gui_state != GUISTATE_IDLE || !lv_app || CURRENT_GUI_MODE > 3
#ifdef CURRENT_GUI_MODE_2
        || CURRENT_GUI_MODE_2 > 3
#endif
        ;
}

int liveview_display_idle()
{
    struct gui_task * current = gui_task_list.current;
    struct dialog * dialog = current->priv;
    extern thunk LiveViewApp_handler;

#if defined(CONFIG_DIGIC_V)
    extern thunk LiveViewShutterApp_handler;
    #endif


    #if defined(CONFIG_LVAPP_HACK_RELOC)
    extern uintptr_t new_LiveViewApp_handler;
    #endif

    return
        LV_NON_PAUSED && 
        DISPLAY_IS_ON &&
        !menu_active_and_not_hidden() && 
        (// gui_menu_shown() || // force LiveView when menu is active, but hidden
            ( gui_state == GUISTATE_IDLE && 
              (dialog->handler == (dialog_handler_t) &LiveViewApp_handler 
                  #if defined(CONFIG_LVAPP_HACK_RELOC)
                  || dialog->handler == (dialog_handler_t) new_LiveViewApp_handler
                  #endif
                  //~ for this, check value of get_current_dialog_handler()
#if defined(CONFIG_DIGIC_V)
                  || dialog->handler == (dialog_handler_t) &LiveViewShutterApp_handler
                  #endif
              ) &&
            CURRENT_GUI_MODE <= 3 && 
            #ifdef CURRENT_GUI_MODE_2
            CURRENT_GUI_MODE_2 <= 3 &&
            #endif
            job_state_ready_to_take_pic() &&
            !mirror_down )
        );
}

// when it's safe to draw zebras and other on-screen stuff
int zebra_should_run()
{
    return liveview_display_idle() && get_global_draw() &&
        !is_zoom_mode_so_no_zebras() &&
        !(clearscreen == 1 && (get_halfshutter_pressed() || dofpreview)) &&
        !WAVEFORM_FULLSCREEN;
}

static int livev_hipriority_should_run(void)
{
    return zebra_should_run() || lut_preview_worker_needed();
}

int zebra_draw_enabled(void)
{
    return monitoring_enabled(zebra_draw);
}

#ifdef CONFIG_SLIM_MENUS
int monitoring_hist_menu_countdown(void)
{
    int cd = 3;
    if (monitoring_enabled(hist_draw) && monitoring_precision(hist_draw))
        cd = 1;
    if (monitoring_enabled(waveform_draw) && monitoring_precision(waveform_draw))
        cd = MIN(cd, 1);
    return cd;
}

int monitoring_slim_precision_scan(void)
{
    return monitoring_precision(hist_draw) || monitoring_precision(waveform_draw);
}
#endif

#ifdef FEATURE_OVERLAYS_IN_PLAYBACK_MODE
static int overlays_playback_running = 0;
static void draw_overlays_playback()
{
    overlays_playback_running = 1;

    if (!PLAY_OR_QR_MODE)
    {
        overlays_playback_running = 0;
        return;
    }

    extern int quick_review_allow_zoom;
    if (quick_review_allow_zoom && image_review_time == 0xff)
    {
        // wait for the camera to switch from QR to PLAY before drawing anything
        while (!PLAY_MODE) msleep(100);
        msleep(500);
    }
    while (!DISPLAY_IS_ON) msleep(100);
    if (!PLAY_OR_QR_MODE)
    {
        overlays_playback_running = 0;
        return;
    }
    if (QR_MODE) msleep(300);

    get_yuv422_vram(); // just to refresh VRAM params

    info_led_on();

    if (PLAY_OR_QR_MODE) EngDrvOut(DIGIC_ZEBRA_REGISTER, 0); // disable Canon highlight warning, looks ugly with both on the screen :)

BMP_LOCK(

    bvram_mirror_clear(); // may be filled with liveview cropmark / masking info, not needed in play mode
    clrscr();

    #ifdef FEATURE_CROPMARKS
    cropmark_redraw();
    #endif

    #ifdef FEATURE_DEFISHING_PREVIEW
    extern int defish_preview;
    if (defish_preview)
    {
        /* to refactor with CBR + separate file */
        extern void defish_draw_play();
        defish_draw_play();
    }
    #endif

    #ifdef FEATURE_SPOTMETER
    if (spotmeter_draw)
        spotmeter_step();
    #endif

    draw_histogram_and_waveform(1);

    #ifdef FEATURE_FALSE_COLOR
    if (falsecolor_draw) 
    {
        draw_false_downsampled();
    }
    else
    #endif
    {
        guess_focus_peaking_threshold();
        draw_zebra_and_focus(1,1);
    }

    bvram_mirror_clear(); // may remain filled with playback zebras 
)

    sync_caches(); // to avoid display artifacts

    info_led_off();
    overlays_playback_running = 0;
}
#endif

int should_draw_bottom_graphs()
{
    if (!lv) return 0;
    if (gui_menu_shown()) return 0;
    int screen_layout = get_screen_layout();
    if (screen_layout == SCREENLAYOUT_4_3 && lv_disp_mode == 0) return 1;
    return 0;
}

#ifdef CONFIG_SLIM_MENUS
/* Slim Live View placement of the Histogram and the Waveform: each sits in
 * its own corner of the film frame (inside the picture), GRAPH_EDGE px in from
 * the frame edges and clear of the info bars.  Corners: 0 bottom right,
 * 1 top right, 2 top left, 3 bottom left; a double tap moves a graph to the
 * next corner counter-clockwise, never onto the other graph's corner. */
#define GRAPH_EDGE 15

static int graph_hist_corner(void)
{
#ifdef FEATURE_HISTOGRAM
    if (monitoring_enabled(hist_draw)) return COERCE(hist_corner, 0, 3);
#endif
    return -1;
}

static int graph_wf_corner(void)
{
    if (!monitoring_enabled(waveform_draw)) return -1;
    int c = COERCE(wf_corner, 0, 3);
    if (c == graph_hist_corner()) c = (c + 1) & 3;   /* never share a corner */
    return c;
}

/* Next free corner counter-clockwise from `c`, skipping `taken` (-1: none). */
static int graph_next_corner(int c, int taken)
{
    int n = (COERCE(c, 0, 3) + 1) & 3;
    if (n == taken) n = (n + 1) & 3;
    return n;
}

/* Place a graph.  ext_* describe everything it draws relative to its origin
 * (border, clip dots): ext_l/ext_t px to the left/above, ext_w x ext_h in
 * all.  Returns the origin; the visible box then sits GRAPH_EDGE px from
 * the frame edges in that corner, whichever graph it is. */
static void graph_slim_place(int corner, int ext_l, int ext_t, int ext_w, int ext_h,
                             int * px, int * py)
{
    int bar_top = get_ml_topbar_pos() + 32;   /* first row under the top bar */
    int bar_bot = get_ml_bottombar_pos();     /* first row of the bottom bar */
    int x1, y1, x2, y2;
    if (!film_canvas_current_rect(&x1, &y1, &x2, &y2) || x2 <= x1 || y2 <= y1)
    {
        x1 = os.x0; x2 = os.x_max - 1;
        y1 = bar_top; y2 = bar_bot - 1;
    }
    /* stay clear of the info bars when the frame runs under them */
    y1 = MAX(y1, bar_top);
    y2 = MIN(y2, bar_bot - 1);

    int right  = (corner == 0 || corner == 1);
    int bottom = (corner == 0 || corner == 3);

    int bx = right ? (x2 + 1 - GRAPH_EDGE - ext_w) : (x1 + GRAPH_EDGE);
    int by = bottom ? (y2 + 1 - GRAPH_EDGE - ext_h) : (y1 + GRAPH_EDGE);

    int x = bx + ext_l;   /* exact: the graphs are not rounded to 4 px any more */
    int y = by + ext_t;

    /* (on HDMI the picture can reach left of x = 0: BMP_W_MINUS is the limit) */
    *px = COERCE(x, BMP_W_MINUS + ext_l, BMP_W_PLUS - ext_w + ext_l);
    *py = COERCE(y, BMP_H_MINUS + ext_t, BMP_H_PLUS - ext_h + ext_t);
}

/* Remember where a graph was drawn.  When it moves or changes size, paint the
 * old spot back exactly as the film frame shows it (black mask, white line,
 * clear picture) so nothing of the mask or the line goes missing. */
struct graph_fp { int x, y, w, h, dirty, ox, oy, ow, oh; };
static struct graph_fp hist_fp = { .x = -1 };
static struct graph_fp wf_fp   = { .x = -1 };

static void graph_footprint(struct graph_fp * f, int x, int y, int w, int h)
{
    if (f->x >= 0 && (x != f->x || y != f->y || w != f->w || h != f->h))
    {
        if (f->dirty)   /* an older spot still waiting: try it first */
            film_canvas_restore_area(f->ox, f->oy, f->ow, f->oh);
        f->dirty = 1;
        f->ox = f->x; f->oy = f->y; f->ow = f->w; f->oh = f->h;
    }
    f->x = x; f->y = y; f->w = w; f->h = h;

    if (f->dirty)
    {
        /* waits (the graph is redrawn on top right after) until the frame is
         * known and current; never falls back to a see-through hole */
        if (film_canvas_restore_area(f->ox, f->oy, f->ow, f->oh))
        {
            f->dirty = 0;
            lens_display_set_dirty();   /* info bars / REC border, if touched */
        }
    }
}

/* Drawn somewhere the footprint must not follow (menu, playback): forget it. */
static void graph_footprint_forget(struct graph_fp * f)
{
    f->x = -1;
    f->dirty = 0;
}

/* Waveform taps, same as the histogram: one tap enlarges/shrinks (after the
 * double-tap window), two quick taps move it to the next corner. */
#define WF_TAP_WINDOW_MS 350
static int wf_tap_pending;
static int wf_tap_time;

static void waveform_touch_tap(void)
{
    int now = get_ms_clock();
    if (wf_tap_pending && now - wf_tap_time <= WF_TAP_WINDOW_MS)
    {
        wf_tap_pending = 0;
        wf_corner = graph_next_corner(graph_wf_corner(), graph_hist_corner());
    }
    else
    {
        wf_tap_pending = 1;
        wf_tap_time = now;
    }
}

static void waveform_touch_poll(void)
{
    if (wf_tap_pending && get_ms_clock() - wf_tap_time > WF_TAP_WINDOW_MS)
    {
        wf_tap_pending = 0;
        wf_full = !wf_full;
        waveform_touch_expanded = 0;
        /* only one graph enlarged at a time */
        if (wf_full) histogram_touch_shrink();
    }
}

/* Monitoring rows Histogram / Waveform: Left/Right steps OFF, ON (bottom
 * right), ON (top right), ON (top left), ON (bottom left), skipping the
 * corner the other graph is in.  The value always reads ON; the menu draws
 * a corner arrow after it on the selected row (monitoring_menu_corner).
 * Same corner setting as the LCD double tap. */
static int graph_menu_step(int pos, int delta, int taken)
{
    for (int k = 0; k < 5; k++)
    {
        pos = (pos + (delta < 0 ? 4 : 1)) % 5;
        if (pos == 0 || pos - 1 != taken) break;
    }
    return pos;
}

static MENU_SELECT_FUNC(hist_slim_select)
{
#ifdef FEATURE_HISTOGRAM
    int pos = monitoring_enabled(hist_draw) ? 1 + COERCE(hist_corner, 0, 3) : 0;
    pos = graph_menu_step(pos, delta, graph_wf_corner());
    if (pos == 0)
        hist_draw = MONITOR_OFF;
    else
    {
        hist_corner = pos - 1;
        hist_draw = MONITOR_PERFORMANCE;
    }
#endif
}

static MENU_SELECT_FUNC(wf_slim_select)
{
    int pos = monitoring_enabled(waveform_draw) ? 1 + graph_wf_corner() : 0;
    pos = graph_menu_step(pos, delta, graph_hist_corner());
    if (pos == 0)
        waveform_draw = MONITOR_OFF;
    else
    {
        wf_corner = pos - 1;
        waveform_draw = MONITOR_PERFORMANCE;
    }
}

/* For the menu: the corner (0..3) of the graph this row turns on, or -1. */
int monitoring_menu_corner(struct menu_entry * e)
{
    if (!e) return -1;
#ifdef FEATURE_HISTOGRAM
    if (e->priv == &hist_draw)
        return graph_hist_corner();
#endif
    if (e->priv == &waveform_draw)
        return graph_wf_corner();
    return -1;
}

/* INFO button (Settings > INFO Button = Histogram / Waveform), for HDMI
 * where there is no touch screen:
 *   Histogram: OFF -> ON -> Large -> OFF
 *   Waveform:  OFF -> ON -> Large -> OFF
 * Only one graph is enlarged at a time. */
/* INFO / SET shortcut to one Focus Assist mode: on, and pressed again back to whatever Focus
 * Assist was before (OFF if it was this mode already) */
static int focus_assist_before_shortcut = FOCUS_ASSIST_OFF;
static void focus_assist_shortcut(int mode)
{
    if (focus_assist_mode != mode)
    {
        focus_assist_before_shortcut = focus_assist_mode;
        focus_assist_mode = mode;
    }
    else
    {
        int back = focus_assist_before_shortcut;
        focus_assist_mode = (back == mode) ? FOCUS_ASSIST_OFF : back;
    }
    slim_focus_assist_apply_mode();
    if (!focus_boxes) redraw();
}

/* tool: 1 Histogram, 2 Waveform (OFF -> ON -> Large -> OFF); 3 Boxes (Tripod), 4 Boxes (Handheld), 5 Spot Meter
 * (on / off) */
void monitoring_info_cycle(int tool)
{
    if (tool == 3 || tool == 4)
    {
        focus_assist_shortcut(tool == 3 ? FOCUS_ASSIST_BOXES : FOCUS_ASSIST_BOXES_II);
        return;
    }
#ifdef FEATURE_SPOTMETER
    if (tool == 5)
    {
        spotmeter_draw = !spotmeter_draw;
        return;
    }
#endif
    if (tool == 1)
    {
#ifdef FEATURE_HISTOGRAM
        if (!monitoring_enabled(hist_draw))
        {
            histogram_touch_shrink();
            hist_draw = MONITOR_PERFORMANCE;
        }
        else if (histogram_touch_scale() == 1)
        {
            wf_full = 0;
            histogram_touch_set_expanded(1);
        }
        else
        {
            hist_draw = MONITOR_OFF;
            histogram_touch_shrink();
            redraw();
        }
#endif
    }
    else if (tool == 2)
    {
        if (!monitoring_enabled(waveform_draw))
        {
            wf_full = 0;
            waveform_draw = MONITOR_PERFORMANCE;
        }
        else if (!wf_full)
        {
            wf_full = 1;
            histogram_touch_shrink();
        }
        else
        {
            waveform_draw = MONITOR_OFF;
            wf_full = 0;
            redraw();
        }
    }
}
#endif


void draw_histogram_and_waveform(int allow_play)
{
#ifdef CONFIG_SLIM_MENUS
    if (menu_white_card_wb_is_active()) return;
#endif

    if (menu_active_and_not_hidden()) return;
    if (!get_global_draw()) return;

    get_yuv422_vram();

#if defined(FEATURE_HISTOGRAM) || defined(FEATURE_WAVEFORM) || defined(FEATURE_VECTORSCOPE)
    if (0
        || monitoring_enabled(hist_draw)
        || monitoring_enabled(waveform_draw)
#if defined(FEATURE_VECTORSCOPE)
        || vectorscope_should_draw()
#endif
        )
    {
        hist_build(); /* also updates waveform and vectorscope */
    }
#endif
    
    if (menu_active_and_not_hidden()) return; // hack: not to draw histo over menu
    if (!get_global_draw()) return;
    if (!liveview_display_idle() && !(PLAY_OR_QR_MODE && allow_play) && !gui_menu_shown()) return;
    if (is_zoom_mode_so_no_zebras()) return;

    int screen_layout = get_screen_layout();
    int hist_scale = histogram_touch_scale();
    int waveform_scale = waveform_touch_expanded ? 2 : 1;

#if defined(CONFIG_SLIM_MENUS) && defined(FEATURE_WAVEFORM)
    /* Slim waveform box first: when it shrinks back from Large, the
     * frame is repainted under it before the histogram is drawn again. */
    int wf_slim = 0, wf_x = 0, wf_y = 0, wf_w = 0, wf_h = 0;
    if (monitoring_enabled(waveform_draw))
    {
        extern int console_visible;
        waveform_touch_poll();
        if (lv && !gui_menu_shown() && !console_visible &&
            WAVEFORM_FACTOR == 1 && !WAVEFORM_FULLSCREEN)
        {
            wf_slim = 1;
            {
                /* Large: twice the size (360 x 108), in the same corner, like the histogram */
                int ww = WAVEFORM_WIDTH * (wf_full ? 2 : 1), wh = 54 * (wf_full ? 2 : 1);
                /* 1 px margin all round (where the border used to be) */
                graph_slim_place(graph_wf_corner(), 1, 1, ww + 2, wh + 2, &wf_x, &wf_y);
                wf_w = ww; wf_h = wh;
                BMP_LOCK( graph_footprint(&wf_fp, wf_x - 1, wf_y - 1, ww + 2, wh + 2); )
            }
        }
        else
            graph_footprint_forget(&wf_fp);
    }
    else
        wf_full = 0;   /* turned off: comes back small */
#endif

#ifdef FEATURE_HISTOGRAM
    if( monitoring_enabled(hist_draw) && !WAVEFORM_FULLSCREEN)
    {
        extern int console_visible;
#ifdef CONFIG_SLIM_MENUS
        int hist_tap = histogram_touch_poll();
        if (hist_tap == 2)
        {
            int wfc = graph_wf_corner();
            hist_corner = graph_next_corner(hist_corner, wfc);
        }
        hist_scale = histogram_touch_scale();
#ifdef FEATURE_WAVEFORM
        /* only one graph enlarged at a time */
        if (hist_tap == 1 && hist_scale == 2) wf_full = 0;
#endif
        if (lv && !gui_menu_shown() && !console_visible)
        {
            int hw = HIST_WIDTH * hist_scale, hh = hist_height * hist_scale;
            int hx, hy;
            /* border: 1 px all round (the bottom one is inside hh) */
            graph_slim_place(COERCE(hist_corner, 0, 3), 1, 1, hw + 2, hh + 2, &hx, &hy);
            BMP_LOCK(
                graph_footprint(&hist_fp, hx - 1, hy - 1, hw + 2, hh + 2);
                hist_draw_image(hx, hy, hist_scale);
            )
        }
        else
        {
            graph_footprint_forget(&hist_fp);
#endif
        #ifdef CONFIG_4_3_SCREEN
        if (PLAY_OR_QR_MODE)
            BMP_LOCK( hist_draw_image( os.x0 + 500,  1, hist_scale); )
        else
        #endif
        if (should_draw_bottom_graphs())
            BMP_LOCK( hist_draw_image( os.x_max - HIST_WIDTH * hist_scale - 4,
                                       480 - hist_height * hist_scale, hist_scale); )
        else if (console_visible)
            BMP_LOCK( hist_draw_image( os.x_max - HIST_WIDTH * hist_scale - 5,
                                       os.y0 + 70, hist_scale); )
        else if (screen_layout == SCREENLAYOUT_3_2)
            BMP_LOCK( hist_draw_image( os.x_max - HIST_WIDTH * hist_scale - 2,
                                       os.y_max - (lv ? os.off_169 + 10 : 0) - hist_height * hist_scale - 1, hist_scale); )
        else
            BMP_LOCK( hist_draw_image( os.x_max - HIST_WIDTH * hist_scale - 5,
                                       os.y0 + 100, hist_scale); )
#ifdef CONFIG_SLIM_MENUS
        }
#endif
    }
#endif

    if (menu_active_and_not_hidden()) return;
    if (!get_global_draw()) return;
    if (!liveview_display_idle() && !(PLAY_OR_QR_MODE && allow_play) && !gui_menu_shown()) return;
    if (is_zoom_mode_so_no_zebras()) return;
        
#ifdef FEATURE_WAVEFORM
    if (monitoring_enabled(waveform_draw))
    {
#ifdef CONFIG_SLIM_MENUS
        if (wf_slim)
        {
            BMP_LOCK( waveform_draw_slim(wf_x, wf_y, wf_w, wf_h, 0); )
        }
        else
        {
#endif
        #ifdef CONFIG_4_3_SCREEN
        if (PLAY_OR_QR_MODE && WAVEFORM_FACTOR == 1)
            BMP_LOCK( waveform_draw_image( os.x0 + 100,  1,
                                            54 * waveform_scale, waveform_scale); )
        else
        #endif
        if (should_draw_bottom_graphs() && WAVEFORM_FACTOR == 1)
            BMP_LOCK( waveform_draw_image( os.x0 + 4,
                                            480 - 54 * waveform_scale,
                                            54 * waveform_scale, waveform_scale); )
        else if (screen_layout == SCREENLAYOUT_3_2 && !WAVEFORM_FULLSCREEN)
        {
            if (WAVEFORM_FACTOR == 1)
                BMP_LOCK( waveform_draw_image( os.x0 + 4,
                                                os.y_max - (lv ? os.off_169 : 0) - (gui_menu_shown() ? 25 : 0) - 54 * waveform_scale,
                                                54 * waveform_scale, waveform_scale); )
            else
                BMP_LOCK( waveform_draw_image( os.x0 + 4,
                                                os.y_max - WAVEFORM_HEIGHT * WAVEFORM_FACTOR * waveform_scale - WAVEFORM_OFFSET,
                                                WAVEFORM_HEIGHT * WAVEFORM_FACTOR * waveform_scale, waveform_scale ); );
        }
        else
            BMP_LOCK( waveform_draw_image( os.x0 + (WAVEFORM_FULLSCREEN ? 0 : 4),
                                            os.y_max - WAVEFORM_HEIGHT * WAVEFORM_FACTOR * waveform_scale - WAVEFORM_OFFSET,
                                            WAVEFORM_HEIGHT * WAVEFORM_FACTOR * waveform_scale, waveform_scale ); )
#ifdef CONFIG_SLIM_MENUS
        }
#endif
    }
#endif

#ifdef FEATURE_VECTORSCOPE
    vectorscope_redraw();
#endif
}


static void
clearscreen_task( void* unused )
{
    idle_wakeup_reset_counters(0);

    TASK_LOOP
    {
clearscreen_loop:
        msleep(100);

        //~ bmp_printf(FONT_MED, 100, 100, "%d %d %d", idle_countdown_display_dim, idle_countdown_display_off, idle_countdown_globaldraw);
        
        /* blink LED if screen is turned off */
        idle_led_blink_step(k);

        if (!lv && !lv_paused) continue;

        #ifdef FEATURE_CLEAR_OVERLAYS
        if (clearscreen == 3)
        {
            if (liveview_display_idle() && !gui_menu_shown())
            {
                bmp_off();
            }
            else
            {
                bmp_on();
            }
        }
        
        if (clearscreen == 4)
        {
            if (RECORDING)
            {
                bmp_off();
            }
            else
            {
                bmp_on();
            }
        }

        // clear overlays on shutter halfpress
        if (clearscreen == 1 && (get_halfshutter_pressed() || dofpreview) && !gui_menu_shown())
        {
            BMP_LOCK( clrscr_mirror(); )
            int i;
            for (i = 0; i < (int)clearscreen_delay/20; i++)
            {
                if (i % 10 == 0 && liveview_display_idle()) BMP_LOCK( update_lens_display(1,1); )
                msleep(20);
                if (!(get_halfshutter_pressed() || dofpreview))
                    goto clearscreen_loop;
            }
            bmp_off();
            while ((get_halfshutter_pressed() || dofpreview)) msleep(100);
            bmp_on();
            #ifdef CONFIG_ZOOM_BTN_NOT_WORKING_WHILE_RECORDING
            msleep(100);
            if (get_zoom_overlay_trigger_by_halfshutter()) // this long press should not trigger MZ
                zoom_overlay_toggle();
            #endif
        }
        #endif
        
        #ifdef FEATURE_POWERSAVE_LIVEVIEW
        idle_powersave_step();
        #endif
        
        #ifdef FEATURE_CROPMARKS
        // since this task runs at 10Hz, I prefer cropmark redrawing here
        if (!menu_white_card_wb_is_active())
            cropmark_step();
        #endif
    }
}

TASK_CREATE( "cls_task", clearscreen_task, 0, 0x1a, 0x2000 );

#ifdef CONFIG_SLIM_MENUS
/* Focus Boxes run in their own task (V10 test 7: from the clear-screen task, which waits 100 ms
 * between rounds and does other work, they felt laggy): a pass, then 40 ms of rest (60 over
 * HDMI, where a pass takes longer), so about 12-15 updates a second, recording or not (V10
 * test 8: every 250 ms while recording was too slow).  (Not the zebra task: that one does not
 * run in the x5 crop presets on the LCD.)
 * V10 test 8: with this task at the same priority as the clear-screen task and starting at
 * once, the HDMI monitor stayed black from power-on.  So it now runs at a low priority, waits
 * until ML has finished starting, and stays off for 2 s after Live View starts or the display
 * changes (LCD / HDMI / resolution), while Canon sets the new screen up. */
static void focus_boxes_task(void * unused)
{
    extern int ml_started;
    while (!ml_started) msleep(200);
    int last_disp = -1, settle_until = 0, was_lv = 0;
    TASK_LOOP
    {
        msleep(ext_monitor_hdmi ? 60 : 40);
        /* from the saved setting: the init function runs before the config file is read, so
         * focus_boxes set there was always 0 after a restart (V10 test 6) */
        focus_boxes = focus_boxes_mode_of(focus_assist_mode);
        fb_color = fb_color_of(focus_assist_mode);
        if (!focus_boxes && !fb_valid) { msleep(200); continue; }
        int now = get_ms_clock();
        int disp = (ext_monitor_hdmi ? 1 : 0) | (hdmi_code << 1) | (EXT_MONITOR_CONNECTED ? 0x100 : 0);
        if (disp != last_disp || (lv && !was_lv))
        {
            last_disp = disp;
            settle_until = now + 2000;
            fb_valid = 0;                       /* the screen is being set up again: nothing to erase */
        }
        was_lv = lv;
        if (!lv && !lv_paused) { fb_valid = 0; continue; }  /* left Live View: the screen is redrawn */
        if (now < settle_until) continue;
        if (WF_FULL_ACTIVE) { fb_valid = 0; continue; }   /* under the full-screen waveform */
        /* V10 Face Focus: find the face (slow: outside the screen lock; not while recording, so it
         * cannot cost the recording any frames) */
        if (focus_assist_mode == FOCUS_ASSIST_FACE) { if (!RECORDING) face_detect_step(); }
        else if (face_model || face_img) face_free();
        BMP_LOCK( focus_boxes_step(); )
    }
}
TASK_CREATE( "fbox_task", focus_boxes_task, 0, 0x1e, 0x2000 );
#endif

//~ CONFIG_INT("disable.redraw", disable_redraw, 0);
CONFIG_INT("display.dont.mirror", display_dont_mirror, 1);

// this should be synchronized with
// * graphics code (like zebra); otherwise zebras will remain frozen on screen
// * gui_main_task (to make sure Canon won't call redraw in parallel => crash)
void _redraw_do()
{
    extern int ml_started;
    if (!ml_started) return;
    if (gui_menu_shown()) { menu_redraw(); return; }
    
BMP_LOCK (

#ifdef CONFIG_VARIANGLE_DISPLAY
    if (display_dont_mirror && display_dont_mirror_dirty)
    {
        if (lcd_position == 1)
        {
            /* Canon stub, usually available only on cameras with variable displays */
            extern void NormalDisplay();
            NormalDisplay();
        }
        display_dont_mirror_dirty = 0;
    }
#endif

    //~ if (disable_redraw) 
    //~ {
        //~ clrscr(); // safest possible redraw method :)
    //~ }
    //~ else
    {
        struct gui_task * current = gui_task_list.current;
        struct dialog * dialog = current->priv;

        if (dialog && streq(dialog->type, "DIALOG")) // if dialog seems valid
        {
            // to redraw, we need access to front buffer
            int front_buffer_disabled = canon_gui_front_buffer_disabled();
            if (front_buffer_disabled)
            {
                /* temporarily enable front buffer to allow the redraw */
                canon_gui_enable_front_buffer(0);
            }
            
            dialog_redraw(dialog); // try to redraw (this has semaphores for winsys)
            
            if (front_buffer_disabled)
            {
                /* disable it back */
                
                #ifdef CONFIG_KILL_FLICKER
                idle_kill_flicker();
#else
                canon_gui_disable_front_buffer();
                #endif
            }
        }
        else
        {
            clrscr(); // out of luck, fallback
        }
    }
)

    // ask other stuff to redraw
    afframe_set_dirty();

    #ifdef FEATURE_CROPMARKS
    crop_set_dirty(cropmark_cache_is_valid() ? 2 : 10);
    #endif
    
    menu_set_dirty();
    lens_display_set_dirty();
    zoom_overlay_dirty = 1;
}

void redraw()
{
    fake_simple_button(MLEV_REDRAW);
}

#ifdef FEATURE_GHOST_IMAGE
static int transparent_overlay_flag = 0;
void schedule_transparent_overlay()
{
    transparent_overlay_flag = 1;
}
#endif

static int lens_display_dirty = 0;
void lens_display_set_dirty() 
{ 
    lens_display_dirty = 4; 
    if (menu_active_but_hidden()) // in this case, menu will display bottom bar, force a redraw
        menu_set_dirty(); 
}

int is_focus_peaking_enabled()
{
#ifdef FEATURE_FOCUS_PEAK
    return
        focus_peaking &&
        (lv || (QR_MODE && ZEBRAS_IN_QUICKREVIEW))
        && get_global_draw()
        && !should_draw_zoom_overlay()
    ;
#else
    return 0;
#endif
}

static void digic_zebra_cleanup()
{
#ifdef FEATURE_ZEBRA_FAST
    if (zebra_digic_dirty)
    {
        if (!DISPLAY_IS_ON) return;
        EngDrvOut(DIGIC_ZEBRA_REGISTER, 0); 
        clrscr_mirror();
        alter_bitmap_palette_entry(FAST_ZEBRA_GRID_COLOR, FAST_ZEBRA_GRID_COLOR, 256, 256);
        zebra_digic_dirty = 0;
    }
#endif
}

#ifdef FEATURE_SHOW_OVERLAY_FPS
void update_lv_fps() // to be called every 10 seconds
{
    if (show_lv_fps) bmp_printf(FONT_MED, 50, 50, "%d.%d fps ", fps_ticks/10, fps_ticks%10);
    fps_ticks = 0;
}
#endif

// Items which need a high FPS
// Magic Zoom, Focus Peaking, zebra*, spotmeter*, false color*
// * = not really high FPS, but still fluent
 static void
livev_hipriority_task( void* unused )
{
    msleep(1000);
    
    #ifdef FEATURE_CROPMARKS
    find_cropmarks();
    #endif
    
    #ifdef FEATURE_LV_DISPLAY_PRESETS
    update_disp_mode_bits_from_params();
    #endif
    
    TASK_LOOP
    {
        //~ vsync(&YUV422_LV_BUFFER_DISPLAY_ADDR);
        fps_ticks++;

        while (is_mvr_buffer_almost_full())
        {
            msleep(100);
        }

#ifdef CONFIG_SLIM_MENUS
        /* This is an exclusive calibration screen. Leave its bitmap pixels
         * untouched while it is active; repainting the RBF text every frame
         * was itself visible as flicker. Live View continues underneath. */
        if (menu_white_card_wb_is_active())
        {
            /* Keep all white-card bitmap access in this renderer. Timer and
             * input callbacks only request a paint or clear operation. */
            BMP_LOCK(menu_white_card_wb_render_step();)
            msleep(20);
            continue;
        }
#endif

        int zd = monitoring_enabled(zebra_draw) && (lv_luma_is_accurate() || PLAY_OR_QR_MODE) && (zebra_rec || NOT_RECORDING); // when to draw zebras (should match the one from draw_zebra_and_focus)
#ifdef CONFIG_SLIM_MENUS
        int hide_zebras_for_dual_iso = slim_hide_zebras_during_dual_iso_recording();
        if (hide_zebras_for_dual_iso) zd = 0;

        /* Remove the last zebra pixels once, at record start. The normal
         * overlay passes repaint their own pixels on following frames. */
        static int dual_iso_zebras_cleared = 0;
        if (hide_zebras_for_dual_iso && !dual_iso_zebras_cleared)
        {
            BMP_LOCK(clrscr_mirror();)
            dual_iso_zebras_cleared = 1;
        }
        else if (!hide_zebras_for_dual_iso)
        {
            dual_iso_zebras_cleared = 0;
        }
#endif
        if (!zd) digic_zebra_cleanup();
        
#ifdef CONFIG_RAW_LIVEVIEW
        static int raw_flag = 0;
#endif
        
        if (!livev_hipriority_should_run())
        {
            /* A LUT may have just been suspended by REC or x10 while Global
             * Draw is off. Run filter cleanup once before this task sleeps. */
            #ifdef CONFIG_DISPLAY_FILTERS
            extern void display_filter_step(int frame_number);
            if (lv && !PLAY_OR_QR_MODE && !MENU_MODE)
                display_filter_step(k);
            #endif
            while (clearscreen == 1 && (get_halfshutter_pressed() || dofpreview)) msleep(100);
            while (RECORDING_H264_STARTING) msleep(100);
            if (!livev_hipriority_should_run())
            {
                digic_zebra_cleanup();
                if (lv && !gui_menu_shown()) redraw();
                #ifdef CONFIG_ELECTRONIC_LEVEL
                if (lv) disable_electronic_level();
                #endif
                #ifdef CONFIG_RAW_LIVEVIEW
                if (raw_flag) { raw_lv_release(); raw_flag = 0; }
                #endif
                while (!livev_hipriority_should_run())
                {
                    msleep(100);
                }
                vram_params_set_dirty();
                zoom_overlay_triggered_by_focus_ring_countdown = 0;
                crop_set_dirty(10);
                msleep(500);
            }
            if (!livev_hipriority_should_run())
            {
                /* false alarm */
                continue;
            }
        }
        #if 0
        draw_cropmark_area(); // just for debugging
        struct vram_info * lv = get_yuv422_vram();
        struct vram_info * hd = get_yuv422_hd_vram();
        bmp_printf(FONT_MED, 100, 100, "ext:%d%d%d \nlv:%x %dx%d \nhd:%x %dx%d ", EXT_MONITOR_RCA, ext_monitor_hdmi, hdmi_code, lv->vram, lv->width, lv->height, hd->vram, hd->width, hd->height);
        #endif

        #ifdef CONFIG_RAW_LIVEVIEW
        int raw_needed = 0;

        /* if picture quality is raw, switch the LiveView to raw mode (photo, zoom 1x) */
        int raw = pic_quality & 0x60000;
        if (raw && lv_dispsize == 1 && !is_movie_mode())
        {
            /* only raw zebras, raw histogram and raw spotmeter are working in LV raw mode */
            /* 70D has problems with RAW zebras */
            /* ToDo: Adjust with appropriate internals-config: CONFIG_NO_RAW_ZEBRAS */
            if (monitoring_enabled(zebra_draw) && raw_zebra_enable == 1) raw_needed = 1;        /* raw zebras: always */
            if (monitoring_enabled(hist_draw) && RAW_HISTOGRAM_ENABLED) raw_needed = 1;          /* raw hisogram (any kind) */
#ifdef CONFIG_SLIM_MENUS
            if (monitoring_enabled(waveform_draw)) raw_needed = 1;                               /* slim waveform uses raw scan */
#endif
            if (spotmeter_draw && spotmeter_formula == 3) raw_needed = 1;   /* spotmeter, units: raw */
        }

        if (!raw_flag && raw_needed)
        {
            /* do we need any raw overlays? enable LV raw mode if we don't already have it */
            raw_lv_request();
            raw_flag = 1;
        }
        if (raw_flag && !raw_needed)
        {
            /* if we no longer need raw overlays, keep LiveView in normal mode (it does less stuff) */
            raw_lv_release();
            raw_flag = 0;
        }
        #endif

        int mz = should_draw_zoom_overlay();

        _lv_vsync(mz);
        guess_fastrefresh_direction();

        #ifdef FEATURE_MAGIC_ZOOM
        if (mz)
        {
            //~ msleep(k % 50 == 0 ? MIN_MSLEEP : 10);
            if (zoom_overlay_dirty) BMP_LOCK( clrscr_mirror(); )
            draw_zoom_overlay(zoom_overlay_dirty);
            //~ BMP_LOCK( if (lv)  )
            zoom_overlay_dirty = 0;
            //~ crop_set_dirty(10); // don't draw cropmarks while magic zoom is active
            // but redraw them after MZ is turned off
            //~ continue;
        }
        else
        #endif
        {
            if (!zoom_overlay_dirty) { redraw(); msleep(700); } // redraw cropmarks after MZ is turned off
            zoom_overlay_dirty = 1;

            msleep(10);

            #ifdef CONFIG_DISPLAY_FILTERS
            /* to refactor with CBR */
            extern void display_filter_step(int frame_number);
            display_filter_step(k);
            #endif
            
            if (WF_FULL_ACTIVE)
            {
                /* full-screen waveform: no zebras, false color or focus aids over it */
            }
            else
            #ifdef FEATURE_FALSE_COLOR
            if (falsecolor_draw)
            {
                if (k % (RECORDING ? 6 : 4) == 0)
                    BMP_LOCK( if (lv) draw_false_downsampled(); )
            }
            else
            #endif
            {
                BMP_LOCK(
                    if (lv)
                        draw_zebra_and_focus(
                            k % (focus_peaking ? 5 : 3) == 0, /* zebras retain their normal refresh rate */
                            k % (RECORDING ? 3 : 2) == 1  /* should redraw focus peaking? */
                        );
                )
            }
        }

        #ifdef FEATURE_SPOTMETER
        // update spotmeter every second, not more often than that
        static int spotmeter_aux = 0;
#ifdef CONFIG_SLIM_MENUS
        /* raw Spot Meter: 4 readings a second; erased when turned off */
        if (!spotmeter_draw || WF_FULL_ACTIVE)
            BMP_LOCK( spotmeter_slim_hide(); )
        else if (should_run_polling_action(SM_REFRESH, &spotmeter_aux))
            BMP_LOCK( spotmeter_step(); )
#else
        if (spotmeter_draw && !WF_FULL_ACTIVE && should_run_polling_action(1000, &spotmeter_aux))
            BMP_LOCK( if (lv) spotmeter_step(); )
#endif
        #endif

        #ifdef CONFIG_ELECTRONIC_LEVEL
        if (electronic_level && k % (RECORDING ? 3 : 2))
            BMP_LOCK( if (lv) show_electronic_level(); )
        #endif

        #ifdef FEATURE_REC_NOTIFY
        /* to refactor with CBR */
        extern void rec_notify_continuous(int called_from_menu);
        if (k % 8 == 7) rec_notify_continuous(0);
        #endif
        
        #ifdef FEATURE_MAGIC_ZOOM
        if (zoom_overlay_triggered_by_focus_ring_countdown)
        {
            zoom_overlay_triggered_by_focus_ring_countdown--;
        }
        #endif
                
        int m = 100;
        if (lens_display_dirty) m = 10;
        if (should_draw_zoom_overlay()) m = 100;
        
        int kmm = k % m;
        if (!gui_menu_shown()) // don't update everything in one step, to reduce magic zoom flicker
        {

            if (kmm == 2)
            {
                BMP_LOCK( if (lv) update_lens_display(1,0); );
                if (lens_display_dirty) lens_display_dirty--;
            }

            if (kmm == 8)
            {
                BMP_LOCK( if (lv) update_lens_display(0,1); );
                if (lens_display_dirty) lens_display_dirty--;
            }
        }

    }
}

static void loprio_sleep()
{
#ifdef CONFIG_SLIM_MENUS
    int fast_refresh =
        (monitoring_enabled(hist_draw) && monitoring_precision(hist_draw)) ||
        (monitoring_enabled(waveform_draw) && monitoring_precision(waveform_draw));
    /* Histogram, waveform and similar low-priority overlays need not run
     * at their idle cadence while the recorder is writing frames. */
    (void) fast_refresh;
    /* This sleep runs twice per overlay pass.  With Histogram or Waveform on:
     * about 10 refreshes a second in standby, 4 while recording (was 2.5
     * and 2).  Otherwise the old pace. */
    if (monitoring_enabled(hist_draw) || monitoring_enabled(waveform_draw))
        msleep(RECORDING ? 125 : 50);
    else
        msleep(RECORDING ? 250 : 200);
#else
    msleep(200);
#endif
    while (is_mvr_buffer_almost_full()) msleep(100);
}

// Items which do not need a high FPS, but are CPU intensive
// histogram, waveform...
static void
livev_lopriority_task( void* unused )
{
    msleep(500);
    TASK_LOOP
    {
        #ifdef FEATURE_CROPMARKS
        #ifdef FEATURE_GHOST_IMAGE
        if (transparent_overlay_flag)
        {
            transparent_overlay_from_play();
            transparent_overlay_flag = 0;
        }
        #endif

        // here, redrawing cropmarks does not block fast zoom
        if (crop_enabled && cropmarks_play && PLAY_MODE && DISPLAY_IS_ON && (int32_t)MEM(IMGPLAY_ZOOM_LEVEL_ADDR) <= 0)
        {
            msleep(500);
            if (PLAY_MODE && DISPLAY_IS_ON && ((int32_t)(int32_t)MEM(IMGPLAY_ZOOM_LEVEL_ADDR) <= 0)) // double-check
            {
                cropmark_redraw();
                if ((int32_t)(int32_t)MEM(IMGPLAY_ZOOM_LEVEL_ADDR) >= 0) redraw(); // whoops, CTRL-Z, CTRL-Z :)
            }
        }
        #endif

        loprio_sleep();
        if (!zebra_should_run())
        {
            if (WAVEFORM_FULLSCREEN && liveview_display_idle() && get_global_draw() && !is_zoom_mode_so_no_zebras() && !gui_menu_shown())
            {
                if (get_halfshutter_pressed()) clrscr();
                else draw_histogram_and_waveform(0);
            }
            continue;
        }

#ifdef CONFIG_SLIM_MENUS
        /* V10: with the histogram or waveform on, one sleep per pass in standby (about twice as
         * many refreshes); while recording, the same as before */
        if (RECORDING || !(monitoring_enabled(hist_draw) || monitoring_enabled(waveform_draw)))
#endif
        loprio_sleep();

        if (!gui_menu_shown())
            draw_histogram_and_waveform(0);
    }
}

#define HIPRIORITY_TASK_PRIO 0x18

TASK_CREATE( "livev_hiprio_task", livev_hipriority_task, 0, HIPRIORITY_TASK_PRIO, 0x4000 );
TASK_CREATE( "livev_loprio_task", livev_lopriority_task, 0, 0x1f, 0x8000 );

// these may be out of order for config compatibility
void update_disp_mode_bits_from_params()
{
//~ BMP_LOCK(
    uint32_t bits =
        (global_draw & 1      ? 1<<0 : 0) |
        (monitoring_enabled(zebra_draw) ? 1<<1 : 0) |
#ifdef FEATURE_HISTOGRAM
        (monitoring_enabled(hist_draw)  ? 1<<2 : 0) |
#endif
        (crop_enabled         ? 1<<3 : 0) |
        (monitoring_enabled(waveform_draw) ? 1<<4 : 0) |
        (falsecolor_draw      ? 1<<5 : 0) |
        (spotmeter_draw       ? 1<<6 : 0) |
        (global_draw & 2      ? 1<<7 : 0) |
        (focus_peaking        ? 1<<8 : 0) |
        (zoom_overlay_enabled ? 1<<9 : 0) |
        (transparent_overlay  ? 1<<10: 0) |
        (electronic_level     ? 1<<11: 0) |
        //~ (defish_preview       ? 1<<12: 0) |
#ifdef FEATURE_VECTORSCOPE
        (vectorscope_should_draw() ? 1<<13: 0) |
#else
        0 |
#endif
        0;
        
    if (disp_mode == 1) disp_mode_a = bits;
    else if (disp_mode == 2) disp_mode_b = bits;
    else if (disp_mode == 3) disp_mode_c = bits;
    else disp_mode_x = bits;
//~ )
}

void update_disp_mode_params_from_bits()
{
//~ BMP_LOCK(
    uint32_t bits = disp_mode == 1 ? disp_mode_a : 
                    disp_mode == 2 ? disp_mode_b :
                    disp_mode == 3 ? disp_mode_c : disp_mode_x;

    int global_draw_0    = bits & (1<<0) ? 1 : 0;
#ifdef CONFIG_SLIM_MENUS
    zebra_draw           = 0;   /* V10: zebras removed */
#else
    zebra_draw           = bits & (1<<1) ? 1 : 0;
#endif
#ifdef FEATURE_HISTOGRAM
    hist_draw            = bits & (1<<2) ? 1 : 0;
#endif
#ifdef CONFIG_SLIM_MENUS
    crop_enabled         = 0;   /* no Cropmarks row in Slim */
#else
    crop_enabled         = bits & (1<<3) ? 1 : 0;
#endif
    waveform_draw        = bits & (1<<4) ? 1 : 0;
#ifdef CONFIG_SLIM_MENUS
    falsecolor_draw      = 0;   /* V10: False Color removed */
#else
    falsecolor_draw      = bits & (1<<5) ? 1 : 0;
#endif
    spotmeter_draw       = bits & (1<<6) ? 1 : 0;
    int global_draw_1    = bits & (1<<7) ? 1 : 0;
    focus_peaking        = bits & (1<<8) ? 1 : 0;
    zoom_overlay_enabled = bits & (1<<9) ? 1 : 0;
    transparent_overlay  = bits & (1<<10)? 1 : 0;
    electronic_level     = bits & (1<<11)? 1 : 0;
    //~ defish_preview       = bits & (1<<12)? 1 : 0;
#ifdef FEATURE_VECTORSCOPE
    vectorscope_request_draw(bits & (1<<13)? 1 : 0);
#endif
    global_draw = global_draw_0 + global_draw_1 * 2;
//~ end:
//~ )
}

int get_disp_mode() { return disp_mode; }

static void toggle_disp_mode_menu(void *priv, int delta) {
    if (!disp_profiles_0) menu_toggle_submenu();
    else toggle_disp_mode();
}

int toggle_disp_mode()
{
    update_disp_mode_bits_from_params();
    idle_wakeup_reset_counters(-3);
    disp_mode = MOD(disp_mode + 1, disp_profiles_0 + 1);
    BMP_LOCK( do_disp_mode_change(); )
    //~ menu_set_dirty();
    return disp_mode == 0;
}
static void do_disp_mode_change()
{
    if (gui_menu_shown()) 
    { 
        update_disp_mode_params_from_bits(); 
        return; 
    }
    
    display_on();
    bmp_on();
    clrscr();
    idle_globaldraw_dis();
    //~ redraw();
    bmp_printf(SHADOW_FONT(FONT_LARGE), 50, 50, "Display preset: %d", disp_mode);
    msleep(250);
    idle_globaldraw_en();
    update_disp_mode_params_from_bits();
    redraw();
}

int handle_disp_preset_key(struct event * event)
{
    // the INFO key may be also used for enabling powersaving right away
    // if display presets are off: pressing INFO will go to powersave (if any of those modes are enabled)
    // if display presets are on: powersave will act somewhat like an extra display preset
    
    if (event->param == BGMT_INFO)
    {
        if (!disp_profiles_0)
            return handle_powersave_key(event);

        if (!lv && !LV_PAUSED) return 1;
        if (IS_FAKE(event)) return 1;
        if (gui_menu_shown()) return 1;
        
        if (idle_is_powersave_enabled_on_info_disp_key())
        {
            if (disp_mode == disp_profiles_0 && !idle_is_powersave_active())
                return handle_powersave_key(event);
            else
                toggle_disp_mode(); // and wake up from powersave
        }
        else
        {
            toggle_disp_mode();
        }
        return 0;
    }
    return 1;
}

#ifdef FEATURE_OVERLAYS_IN_PLAYBACK_MODE
static int overlays_playback_displayed = 0;

static void overlays_playback_clear()
{
    if (overlays_playback_displayed)
    {
        clrscr();
        digic_zebra_cleanup();
        redraw();
        overlays_playback_displayed = 0;
    }
}

/* called from GUI handler */
static void overlays_playback_toggle()
{
    if (overlays_playback_running)
        return;
    
    if (!overlays_playback_displayed)
    {
        extern int task_slots_spare(void);
        if (!task_slots_spare()) return;    /* keep task slots for the camera */
        /* this may take about 1 second, so let's run it outside GuiMainTask */
        overlays_playback_running = 1;
        task_create("lv_playback", 0x1a, 0x8000, draw_overlays_playback, 0);
        overlays_playback_displayed = 1;
    }
    else
    {
        overlays_playback_clear();
    }
}

int handle_overlays_playback(struct event * event)
{
    // enable LiveV stuff in Play mode
    if (PLAY_OR_QR_MODE)
    {
        switch(event->param)
        {
#if defined(BTN_ZEBRAS_FOR_PLAYBACK) && defined(BTN_ZEBRAS_FOR_PLAYBACK_NAME)
            case BTN_ZEBRAS_FOR_PLAYBACK:
                /* used in PLAY mode (user pressed button to toggle overlays) */
                overlays_playback_toggle();
                return 0;
#endif
            case MLEV_TRIGGER_ZEBRAS_FOR_PLAYBACK:
                /* used in QuickReview mode - always show the overlays, no toggle */
                overlays_playback_displayed = 0;
                overlays_playback_toggle();
                return 0;
        }
        
        if (event->param == GMT_OLC_INFO_CHANGED)
            return 1;

        #ifdef GMT_GUICMD_PRESS_BUTTON_SOMETHING
        else if (event->param == GMT_GUICMD_PRESS_BUTTON_SOMETHING)
            return 1;
        #endif

        else
        {
            /* some button pressed in play mode, while ML overlays are active? clear them */
            overlays_playback_clear();
        }
    }
    else
    {
        /* got out of play mode? ML overlays are for sure no longer active */
        overlays_playback_displayed = 0;
    }
    return 1;
}
#endif

static void zebra_init()
{
#ifdef CONFIG_SLIM_MENUS
    /* Keep LiveView overlays available; use Monitoring → Kill Global Draw for rec. */
    if (global_draw > 1)
        global_draw = 1;
    if (!global_draw)
        global_draw = 1;
    zebra_raw_underexposure = 0;
    #ifdef FEATURE_RAW_ZEBRAS
    raw_zebra_enable = 1;
    #endif
    hist_type = 2;
    hist_log = 0;
    hist_meter = 0;
    hist_warn = 1; /* slim has no Clip warning menu; dots always follow histogram */
    zebra_draw = 0;   /* V10: zebras removed from Slim */
    falsecolor_draw = 0;   /* V10: False Color removed from Slim */
    if (hist_draw > MONITOR_PERFORMANCE) hist_draw = MONITOR_PERFORMANCE;
    if (waveform_draw > MONITOR_PERFORMANCE) waveform_draw = MONITOR_PERFORMANCE;
    /* Bitmap cropmarks have no menu row any more: never leave one on. */
    crop_enabled = 0;
    /* Waveform background: semi-transparent black, like the histogram. */
    waveform_bg = COLOR_BG;
    #if defined(CONFIG_DISPLAY_FILTERS) && defined(FEATURE_FOCUS_PEAK_DISP_FILTER)
    /* Do not let an old hidden display-filter preference replace Slim's
     * expected red-dot Focus Peaking overlay. */
    focus_peaking_disp = 0;
    #endif
    slim_focus_assist_apply_mode();
    zebra_init_slim_palette_for_mode();
#endif
    precompute_yuv2rgb();
    menu_add( "Overlay", zebra_menus, COUNT(zebra_menus) );
    #ifdef CONFIG_SLIM_MENUS
    /* Monitoring page grouped by use: focus, then exposure tools
     * (Histogram, Waveform, Spot Meter; False Color is hidden), then framing and look. */
    menu_move_entry_after("Overlay", "False Color", "Focus Assist");
    menu_move_entry_after("Overlay", "Histogram", "False Color");
    menu_move_entry_after("Overlay", "Waveform", "Histogram");
    #endif
    menu_add( "Debug", livev_dbg_menus, COUNT(livev_dbg_menus) );
    //~ menu_add( "Movie", movie_menus, COUNT(movie_menus) );
    //~ menu_add( "Config", cfg_menus, COUNT(cfg_menus) );
    #if defined(FEATURE_CROPMARKS) && !defined(CONFIG_SLIM_MENUS)
    menu_add( "Overlay", cropmarks_menu, COUNT(cropmarks_menu) );
    #endif
    #ifdef CONFIG_SLIM_MENUS
    bw_preview_add_slim_menu();     /* fills the "B&W Preview" placeholder, after Cropmarks */
    #ifdef FEATURE_ANAMORPHIC_PREVIEW
    anamorphic_preview_add_slim_menu(); /* fills the "Anamorphic" placeholder, right after Cropmarks */
    #endif
    #endif
}

INIT_FUNC(__FILE__, zebra_init);


static void make_overlay()
{
    clrscr();

    bmp_printf(FONT_MED, 0, 0, "Saving overlay...");

    struct vram_info * vram = get_yuv422_vram();
    uint8_t * const lvram = vram->vram;
    if (!lvram) return;

    uint8_t * const bvram = bmp_vram();
    if (!bvram) return;

    // difficulty: in play mode, image buffer may have different size/position than in LiveView
    // => normalized xn and yn will fix this
    for (int yn = 0; yn < 480; yn++)
    {
        int y = N2BM_Y(yn);
        //~ int k;
        uint16_t * const v_row = (uint16_t*)( lvram        + BM2LV_R(y)); // 1 pixel
        uint8_t  * const b_row = (uint8_t*) ( bvram        + BM_R(y));    // 1 pixel
        uint8_t  * const m_row = (uint8_t*) ( bvram_mirror + BM_R(yn));    // 1 pixel
        uint16_t* lvp; // that's a moving pointer through lv vram
        uint8_t* bp;   // through bmp vram
        uint8_t* mp;   // through bmp vram mirror
        for (int xn = 0; xn < 720; xn++)
        {
            int x = N2BM_X(xn);
            lvp = v_row + BM2LV_X(x);
            bp = b_row + x;
            mp = m_row + xn;
            *bp = *mp = ((*lvp) * 41 >> 16) + 38;
        }
    }
    FILE* f = FIO_CreateFile("ML/DATA/overlay.dat");
    if (f)
    {
        /* note: bvram_mirror's size is smaller than BMP_VRAM_SIZE */
        FIO_WriteFile( f, (const void *) bvram_mirror, BMPPITCH * 480);
        FIO_CloseFile(f);
        bmp_printf(FONT_MED, 0, 0, "Overlay saved.   ");
    }
    else
    {
        bmp_printf(FONT_MED, 0, 0, "Overlay error.   ");
    }
    msleep(1000);
}

static void show_overlay()
{
    const char * overlay_filename = "ML/DATA/overlay.dat";
    if (!is_file(overlay_filename))
    {
        /* no overlay configured yet */
        return;
    }

    get_yuv422_vram();
    uint8_t * const bvram = bmp_vram_real();
    if (!bvram) return;
    
    clrscr();

    int size = 0;
    void * overlay = read_entire_file(overlay_filename, &size);
    if (!overlay)
    {
        ASSERT(0);
        return;
    }

    for (int y = os.y0; y < os.y_max; y++)
    {
        int yn = BM2N_Y(y);
        int ym = yn - (int)transparent_overlay_offy; // normalized with offset applied
        uint8_t * const b_row = (uint8_t*)( bvram + y * BMPPITCH);     // 1 pixel
        uint8_t * const m_row = (uint8_t*)( overlay + ym * BMPPITCH);  // 1 pixel
        uint8_t* bp;  // through bmp vram
        uint8_t* mp;  // through our overlay
        if (ym < 0 || ym >= 480) continue;

        for (int x = os.x0; x < os.x_max; x++)
        {
            int xn = BM2N_X(x);
            int xm = xn - (int)transparent_overlay_offx;
            bp = b_row + x;
            mp = m_row + xm;
            if (((x+y) % 2) && xm >= 0 && xm < 720)
                *bp = *mp;
        }
    }

    bvram_mirror_clear();
    afframe_clr_dirty();

    free(overlay);
}

static void transparent_overlay_from_play()
{
    /* go to play mode if not already there */
    enter_play_mode();
    
    /* create overlay from current image */
    make_overlay();

    /* go to LiveView */
    force_liveview();
    
    /* the overlay will now be displayed from cropmarks.c */
}

PROP_HANDLER(PROP_LV_ACTION)
{
    zoom_overlay_triggered_by_focus_ring_countdown = 0;
    
    idle_globaldraw_disable = 0;
    if (buf[0] == 0) lv_paused = 0;
    
    #ifdef FEATURE_EXPO_OVERRIDE
    bv_auto_update();
    #endif
    
    #ifdef FEATURE_LV_ZOOM_SETTINGS
    zoom_sharpen_step();
    #endif

}

void peaking_benchmark()
{
    int old_lv = lv;
    int old_peaking = focus_peaking;
    focus_peaking = 1;
    msleep(1000);
    fake_simple_button(BGMT_PLAY);
    msleep(2000);
    int a = get_seconds_clock();
    lv = 1; // lie, to force using the liveview algorithm which is relevant for benchmarking
    for (int i = 0; i < 1000; i++)
    {
        draw_zebra_and_focus(0,1);
    }
    int b = get_seconds_clock();
    NotifyBox(10000, "%d seconds => %d fps", b-a, 1000 / (b-a));
    beep();
    lv = old_lv;
    focus_peaking = old_peaking;
}
