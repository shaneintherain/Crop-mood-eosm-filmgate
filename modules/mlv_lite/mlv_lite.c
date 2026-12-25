/**
 * RAW recording. Similar to lv_rec, with some different internals:
 * 
 * - buffering strategy:
 *      - group the frames in contiguous chunks, up to 32MB, to maximize writing speed
 *        (speed profile depends on buffer size: http://www.magiclantern.fm/forum/index.php?topic=5471 )
 *      - always write if there's something to write, even if that means using a small buffer
 *        (this minimizes idle time for the writing task, keeps memory free in the startup phase,
 *        and has no impact on the sustained write speeds
 *      - always choose the largest unused chunk => this maximizes the sustained writing speed 
 *        (small chunks will only be used in extreme situations, to squeeze the last few frames)
 *      - use any memory chunks that can contain at least one video frame
 *        (they will only be used when recording is about to stop, so no negative impact in sustained write speed)
 * 
 * - edmac_copy_rectangle: we can crop the image and trim the black borders!
 * - edmac operation done outside the LV task (in background, synchronized)
 * - on buffer overflow, it stops or skips frames (user-selected)
 * - using generic raw routines, no hardcoded stuff (should be easier to port)
 * - only for RAW in a single file (do one thing and do it well)
 * - goal #1: 1920x1080 on 1000x cards (achieved and exceeded, reports say 1920x1280 continuous!)
 * - goal #2: maximize number of frames for any given resolution + buffer + card speed configuration
 *   (see buffering strategy; I believe it's close to optimal, though I have no idea how to write a mathematical proof for it)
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

#define __MLV_LITE_C__

#include <module.h>
#include <dryos.h>
#include <property.h>
#include <bmp.h>
#include <menu.h>
#include <config.h>
#include <math.h>
#include <cropmarks.h>
#include <vram.h>
#include <screenshot.h>
#include <film-formats.h>
#include <settings-check.h>
#include "../lv_rec/lv_rec.h"
#include "edmac.h"
#include "edmac-memcpy.h"
#include "../file_man/file_man.h"
#include "patch.h"
#include "lvinfo.h"
#include "beep.h"
#include "raw.h"
#include "histogram.h"
#include "zebra.h"
#include "lens.h"
#include "focus.h"
#include "fps.h"
#include "../mlv_rec/mlv.h"
#include "../mlv_rec/mlv_rec_interface.h"
#include "../trace/trace.h"
#include "powersave.h"
#include "shoot.h"
#include "fileprefix.h"
#include "timer.h"
#include "ml-cbr.h"
#include "../silent/lossless.h"
#include "ml-cbr.h"
#include "../crop_rec/crop_rec.h"

#define MAX_PATH 100

THREAD_ROLE(RawRecTask);            /* our raw recording task */
THREAD_ROLE(ShootTask);             /* polling CBR */

static GUARDED_BY(GuiMainTask) int show_graph = 0;
static GUARDED_BY(GuiMainTask) int show_edmac = 0;

/* from mlv_play module */
extern WEAK_FUNC(ret_0) void mlv_play_file(char *filename);
extern WEAK_FUNC(ret_0) void crop_rec_request_lv_check(void);
extern void idle_kill_flicker_after_menu();

/* Dual ISO: skip ML raw preview while recording (striped dual RAW on LV). */
static int dual_iso_skip_raw_preview(void)
{
    if (!is_movie_mode()) return 0;
    if (get_config_var("isoless.hdr") == 0) return 0;
    return RECORDING_RAW;
}

static int updowntoggle = 0; /* coming from crop_rec.c */
extern int WEAK_FUNC(updowntoggle) Arrows_U_D;

static int leftrighttoggle = 0; /* coming from crop_rec.c */
extern int WEAK_FUNC(leftrighttoggle) Arrows_L_R;

static int morehack = 0; /* coming from crop_rec.c */
extern int WEAK_FUNC(morehack) more_hacks;

static int infotoggle = 0; /* coming from crop_rec.c */
extern int WEAK_FUNC(infotoggle) INFO_button;

static int settoggle = 0; /* coming from crop_rec.c */
extern int WEAK_FUNC(settoggle) SET_button;

static int bitdepth = 0; // coming from crop_rec.c
extern int WEAK_FUNC(bitdepth) bit_depth_analog;
#define OUTPUT_14BIT (bit_depth_analog == 0)
#define OUTPUT_12BIT (bit_depth_analog == 1)
#define OUTPUT_11BIT (bit_depth_analog == 2)
#define OUTPUT_10BIT (bit_depth_analog == 3)

/*
static int fullresmode = 0;
extern int WEAK_FUNC(fullresmode) crop_preset_1x3_res;
*/


/* camera-specific tricks */
static int cam_eos_m = 0;


/**
 * resolution (in pixels) should be multiple of 16 horizontally (see http://www.magiclantern.fm/forum/index.php?topic=5839.0)
 * furthermore, resolution (in bytes) should be multiple of 8 in order to use the fastest EDMAC flags ( http://magiclantern.wikia.com/wiki/Register_Map#EDMAC ),
 * which copy 16 bytes at a time, but only check for overflows every 8 bytes (can be verified experimentally)
 * => if my math is not broken, this traslates to resolution being multiple of 32 pixels horizontally
 * use roughly 10% increments
 **/

static const int resolution_presets_x[] = {  640,  960,  1280,  1600,  1920,  2240,  2560,  2880,  3072,  3520,  4096,  5796 };
#define  RESOLUTION_CHOICES_X       CHOICES("640","960","1280","1600","1920","2240","2560","2880","3072","3520","4096","5796")

static const int aspect_ratio_presets_num[]      = {   5,    4,    3,       8,      25,     239,     235,      22,    2,     185,     16,    5,    3,    4,    12,    1175,    1,    1 };
static const int aspect_ratio_presets_den[]      = {   1,    1,    1,       3,      10,     100,     100,      10,    1,     100,      9,    3,    2,    3,    10,    1000,    1,    2 };
static const char * aspect_ratio_choices[] =       {"5:1","4:1","3:1","2.67:1","2.50:1","2.39:1","2.35:1","2.20:1","2:1","1.85:1", "16:9","5:3","3:2","4:3","1.2:1","1.175:1","1:1","1:2"};

/* config variables */

/* Settings version (see raw_settings_load).  Raise it, and add a block there, when the
 * meaning of a saved value changes. */
#define RAW_SETTINGS_VERSION 1
static CONFIG_INT("raw.cfg_ver", raw_settings_ver, 0);

CONFIG_INT("raw.video.enabled", raw_video_enabled, 1);

/* Card spanning */
static CONFIG_INT("raw.card_spanning", card_spanning, 0);
#define MAX_WRITER_THREADS 2

static CONFIG_INT("raw.res_x", resolution_index_x, 11);
static CONFIG_INT("raw.res_x_fine", res_x_fine, 0);
static CONFIG_INT("raw.aspect.ratio", aspect_ratio_index, 17);

/* ---- Film Format presets: see src/film-formats.h (shared with crop_rec) ---- */
static CONFIG_INT("raw.film.format", film_format_index, 0);

/* The Movie menu Film Format / Frame rows (crop_rec, 1x1 mode) take priority when they
 * offer a film format; otherwise use this module's own Film Format setting. */
static int film_format_effective(void)
{
    int f = crop_rec_film_format();
    if (f > 0 && f < COUNT(film_frames))
        return f;
    return COERCE(film_format_index, 0, COUNT(film_frames) - 1);
}

static CONFIG_INT("raw.write.speed", measured_write_speed, 0);
static int measured_write_speed_thread[MAX_WRITER_THREADS] = {0};
static int measured_compression_ratio = 0;
/* For the recording-time pill only (the menu and pre-record keep using the values above):
 * the compression ratio averaged over about a second, and the card's write speed over the
 * last few seconds (MiB/s x100, like measured_write_speed).  0 = no measurement yet. */
static volatile int pill_compression_ratio = 0;
static int pill_write_speed = 0;

static CONFIG_INT("raw.pre-record", pre_record, 0);
static int pre_record_triggered = 0;    /* becomes 1 once you press REC twice */
static int pre_record_num_frames = 0;   /* how many frames we should pre-record */
static int pre_record_first_frame = 0;  /* first frame index from pre-recording buffer */

static CONFIG_INT("raw.rec-trigger", rec_trigger, 0);
#define REC_TRIGGER_HALFSHUTTER_START_STOP 1
#define REC_TRIGGER_HALFSHUTTER_HOLD 2
#define REC_TRIGGER_HALFSHUTTER_PRE_ONLY 3

static CONFIG_INT("raw.dolly", dolly_mode, 0);
#define FRAMING_CENTER (dolly_mode == 0)
#define FRAMING_PANNING (dolly_mode == 1)

static CONFIG_INT("raw.preview", preview_mode, 1);
#define PREVIEW_AUTO   (preview_mode == 0)
#define PREVIEW_CANON  (preview_mode == 1)
#define PREVIEW_ML     (preview_mode == 2)
#define PREVIEW_HACKED (preview_mode == 3)

static CONFIG_INT("raw.preview_toggle", preview_toggle, 0);

static CONFIG_INT("raw.warm.up", warm_up, 0);
static CONFIG_INT("raw.use.srm.memory", use_srm_memory, 1);
static CONFIG_INT("raw.small.hacks", small_hacks,
#ifdef CONFIG_EOSM
    1  /* ON: faster record start than More/All on EOS M */
#else
    2
#endif
);
static CONFIG_INT("raw.killgd", kill_gd, 0);
/* V10: red border round the screen while recording (easy to see on an external monitor);
 * Settings > REC Border */
static CONFIG_INT("raw.rec.border", rec_border, 1);
/* V10: Settings > Compression: Canon's code table, or the tuned ones for 12 / 11 / 10 bit
 * (lossless.c, lossless_set_tuned_table).  Off by default. */
static CONFIG_INT("raw.tuned.table", tuned_table, 0);
/* V10: clip names.  0 = date/time (M01-1234.MLV); 1..8 = camera A..H, reel and clip
 * (A001C001.MLV): the reel counts up on each new (empty) card, the clip within the reel. */
static CONFIG_INT("raw.clip.names", clip_names, 0);
static CONFIG_INT("raw.reel.last", reel_last, 0);

static CONFIG_INT("raw.h264.proxy", h264_proxy_menu, 0);
static CONFIG_INT("raw.sync_beep", sync_beep, 1);

static CONFIG_INT("raw.output_format", output_format, 3);
#define OUTPUT_14BIT_NATIVE 0
#define OUTPUT_12BIT_UNCOMPRESSED 1
#define OUTPUT_10BIT_UNCOMPRESSED 2
#define OUTPUT_14BIT_LOSSLESS 3
#define OUTPUT_12BIT_LOSSLESS 4
#define OUTPUT_AUTO_BIT_LOSSLESS 5
#define OUTPUT_COMPRESSION (output_format>2)

int which_output_format()
{
    return output_format;
}

/* container BPP (variable for uncompressed, always 14 for lossless JPEG) */
static const int bpp_container[] = { 14, 12, 10, 14, 14, 14, 14, 14, 14 };

/* "fake" lower bit depths using digital gain (for lossless JPEG) */
//static const int bpp_digi_gain[] = { 14, 14, 14, 14, 12, 11, 10,  9,  8 };

#define BPP     bpp_container[output_format]
#define BPP_D   (raw_digital_gain_ok() ? bpp_digital_gain() : 14)

static int bpp_digital_gain()
{
    if (output_format <= OUTPUT_14BIT_LOSSLESS)
    {
        return 14;
    }

    if (output_format == OUTPUT_12BIT_LOSSLESS)
    {
        return 12;
    }

    /* auto, depending on ISO */
    /* 5D3 noise levels (raw_diag, dark frame, 1/50, ISO 100-25600, ~50C):
     * octave code to get recommendations (copy/paste):
     * see https://theory.uchicago.edu/~ejm/pix/20d/tests/noise/noise-p3.html (third figure)
           isos   = [100 200 400 800 1600 3200 6400 12800 25600];
           noises = [6.7 6.9 7.1 7.8  9.0 11.7 16.8  33.6  66.7];   % 3x3 (1080p; 720p is very close)
           noisez = [6.1 6.4 7.1 8.6 11.8 18.4 31.4  62.5 123.5];   % 1:1 (5x zoom, crop modes)
           divide = [1 4 8 16 32 64];
           for i = 1:6,
               fullhd = [log2(2**14/divide(i)), isos(noises/divide(i) < 2.5 & noises/divide(i) > 0.49 )]
               crop11 = [log2(2**14/divide(i)), isos(noisez/divide(i) < 2.5 & noisez/divide(i) > 0.49 )]
           end
     */

    int sampling_x   = raw_capture_info.binning_x + raw_capture_info.skipping_x;
    int sampling_y   = raw_capture_info.binning_y + raw_capture_info.skipping_y;
    int is_crop = (sampling_x == 1 && sampling_y == 1);

    if (lens_info.raw_iso == 0)
    {
        /* no auto ISO, please */
        return 11;
    }

    if (lens_info.iso_analog_raw <= (is_crop ? ISO_400 : ISO_800))
    {
        return 11;
    }

    if (lens_info.iso_analog_raw <= (is_crop ? ISO_1600 : ISO_3200))
    {
        return 10;
    }

    if (lens_info.iso_analog_raw <= (is_crop ? ISO_3200 : ISO_6400))
    {
        return 9;
    }

    return 8;
}

static int default_width_1080p = 0;
static int default_height_1080p = 0;
static int default_width_x5 = 0;
static int default_height_x5 = 0;
static int default_height_720p = 0;

static int raw_digital_gain_ok()
{
    if (output_format > OUTPUT_14BIT_LOSSLESS)
    {
        /* fixme: not working in modes with higher resolution */
        /* the numbers here are an upper bound that should cover all models */
        /* our hi-res crop_rec modes will go higher than these limits, so this heuristic should be OK */
        int default_width  = (lv_dispsize > 1) ? default_width_x5 : default_width_1080p;
        int default_height = (lv_dispsize > 1) ? default_height_x5 : video_mode_fps <= 30 ? default_height_1080p : default_height_720p;

        if (raw_info.width > default_width || raw_info.height > default_height)
        {
            return 0;
        }
    }
    
    /* disable digital gain when using analog gain in crop_rec.c for lower bit-depths */
    if (analog_gain_is_acive() || crop_rec_is_enabled())
    {
        return 0;
    }

    /* no known contraindications */
    /* note: temporary overrides such as half-shutter
     * are handled in setup_bit_depth_digital_gain */
    return 1;
}

/* Recording Status Indicator Options */
#define INDICATOR_OFF        0
#define INDICATOR_IN_LVINFO  1
#define INDICATOR_ON_SCREEN  2
#define INDICATOR_RAW_BUFFER 3

/* auto-choose the indicator style based on global draw settings */
/* GD off: only "on screen" works, obviously */
/* GD on: place it on the info bars to be minimally invasive */
#define indicator_display (show_graph ? INDICATOR_RAW_BUFFER : get_global_draw() ? INDICATOR_IN_LVINFO : INDICATOR_ON_SCREEN)

/* state variables */
static struct semaphore * settings_sem = 0;

/* fixme: resolution parameters are updated from multiple tasks */
/* (though they do not run all at the same time) */
static GUARDED_BY(settings_sem) int res_x = 0;
static GUARDED_BY(settings_sem) int res_y = 0;
static GUARDED_BY(settings_sem) int max_res_x = 0;
static GUARDED_BY(settings_sem) int max_res_y = 0;
static GUARDED_BY(settings_sem) float squeeze_factor = 0;
static GUARDED_BY(settings_sem) int max_frame_size = 0;
static GUARDED_BY(settings_sem) int frame_size_uncompressed = 0;
static GUARDED_BY(settings_sem) int configured_max_frame_size = 0;
static GUARDED_BY(settings_sem) int configured_fullres_buf_size = 0;
static GUARDED_BY(settings_sem) int configured_pre_recording_settings = 0;

static GUARDED_BY(LiveViewTask) int skip_x = 0;
static GUARDED_BY(LiveViewTask) int skip_y = 0;
static GUARDED_BY(LiveViewTask) int frame_offset_x = 0;
static GUARDED_BY(LiveViewTask) int frame_offset_y = 0;
static GUARDED_BY(GuiMainTask)  int frame_offset_delta_x = 0;
static GUARDED_BY(GuiMainTask)  int frame_offset_delta_y = 0;

#define RAW_IDLE      0
#define RAW_PREPARING 1
#define RAW_RECORDING 2
#define RAW_FINISHING 3
#define RAW_PRE_RECORDING 4

static volatile int raw_recording_state = RAW_IDLE;

#ifdef CONFIG_EOSM
static int eosm_slot_rewarm_pending = 0;
#endif

#define RAW_IS_IDLE      (raw_recording_state == RAW_IDLE)
#define RAW_IS_PREPARING (raw_recording_state == RAW_PREPARING)
#define RAW_IS_RECORDING (raw_recording_state == RAW_RECORDING || \
                          raw_recording_state == RAW_PRE_RECORDING)
#define RAW_IS_FINISHING (raw_recording_state == RAW_FINISHING)

#define VIDF_HDR_SIZE 64

/* one video frame */
struct frame_slot
{
    void* ptr;          /* image data */
    int size;           /* total size, including overheads (VIDF, padding);
                           max_frame_size for uncompressed data, lower for compressed */
    int payload_size;   /* size effectively used by image data */
    int frame_number;   /* from 0 to n */
    int is_meta;        /* when used by some other module and does not contain VIDF, disables consistency checks used for video frame slots */
    int write_size;     /* V10: a meta slot written only this far (mlv_rec_trim_slot); 0 = all of it */
    enum {
        SLOT_FREE,          /* available for image capture */
        SLOT_RESERVED,      /* it may become available when resizing the previous slots */
        SLOT_CAPTURING,     /* in progress */
        SLOT_LOCKED,        /* locked by some other module */
        SLOT_FULL,          /* contains fully captured image data */
        SLOT_WRITING        /* it's being saved to card */
    } status;
};

static GUARDED_BY(settings_sem) struct memSuite * shoot_mem_suite = 0;  /* memory suite for our buffers */
static GUARDED_BY(settings_sem) struct memSuite * srm_mem_suite = 0;

static GUARDED_BY(settings_sem) void * fullsize_buffers[2];         /* original image, before cropping, double-buffered */
static GUARDED_BY(LiveViewTask) int fullsize_buffer_pos = 0;        /* which of the full size buffers (double buffering) is currently in use */

/* Semaphore for protecting frame slots and the queue, for card spanning where
 * two threads will be accessing this stuff */
static struct semaphore * queue_sem = 0;

static volatile                 struct frame_slot slots[1023];      /* frame slots */
static GUARDED_BY(settings_sem) int total_slot_count = 0;           /* how many frame slots we have (including the reserved ones) */
static GUARDED_BY(settings_sem) int valid_slot_count = 0;           /* total minus reserved */
static GUARDED_BY(LiveViewTask) int capture_slot = -1;              /* in what slot are we capturing now (index) */
static volatile                 int force_new_buffer = 0;           /* if some other task decides it's better to search for a new buffer */


static GUARDED_BY(LiveViewTask) int writing_queue[COUNT(slots)+1];  /* queue of completed frames (slot indices) waiting to be saved */
static GUARDED_BY(LiveViewTask) int writing_queue_tail = 0;         /* place captured frames here */
static GUARDED_BY(RawRecTask)   int writing_queue_head = 0;         /* extract frames to be written from here */ 

static GUARDED_BY(LiveViewTask) int frame_count = 0;                /* how many frames we have processed */
static GUARDED_BY(LiveViewTask) int skipped_frames = 0;             /* how many frames we had to drop (only done during pre-recording) */
static GUARDED_BY(RawRecTask)   int chunk_frame_count[MAX_WRITER_THREADS] = {0};          /* how many frames in the current file chunk */
static volatile                 int buffer_full = 0;                /* true when the memory becomes full */
       GUARDED_BY(RawRecTask)   char * raw_movie_filename = 0;      /* file name for current (or last) movie */
static GUARDED_BY(RawRecTask)   char chunk_filename[MAX_WRITER_THREADS][MAX_PATH];          /* file name for current movie chunk */
static GUARDED_BY(RawRecTask)   int64_t written_total[MAX_WRITER_THREADS] = {0};          /* how many bytes we have written in this movie */
static GUARDED_BY(RawRecTask)   int64_t written_chunk[MAX_WRITER_THREADS] = {0};          /* same for current chunk */
static GUARDED_BY(RawRecTask)   int writing_time[MAX_WRITER_THREADS] = {0};               /* time spent by raw_video_rec_task in FIO_WriteFile calls */
static GUARDED_BY(RawRecTask)   int idle_time[MAX_WRITER_THREADS] = {0};                  /* time spent by raw_video_rec_task doing something else */
static volatile                 uint32_t edmac_active = 0;
static volatile                 uint32_t skip_frames = 0;

/* for compress_task */
static struct msg_queue * compress_mq = 0;

static GUARDED_BY(RawRecTask)   mlv_file_hdr_t file_hdr[MAX_WRITER_THREADS];
static GUARDED_BY(RawRecTask)   mlv_rawi_hdr_t rawi_hdr;
static GUARDED_BY(RawRecTask)   mlv_rawc_hdr_t rawc_hdr;
static GUARDED_BY(RawRecTask)   mlv_idnt_hdr_t idnt_hdr;
static GUARDED_BY(RawRecTask)   mlv_expo_hdr_t expo_hdr;
static GUARDED_BY(RawRecTask)   mlv_lens_hdr_t lens_hdr;
static GUARDED_BY(RawRecTask)   mlv_rtci_hdr_t rtci_hdr;
static GUARDED_BY(RawRecTask)   mlv_wbal_hdr_t wbal_hdr;
static GUARDED_BY(LiveViewTask) mlv_vidf_hdr_t vidf_hdr;
static GUARDED_BY(RawRecTask)   uint64_t mlv_start_timestamp = 0;
       GUARDED_BY(RawRecTask)   uint32_t raw_rec_trace_ctx = TRACE_ERROR;

static int raw_rec_should_preview(void);
static void kill_gd_bars_restore(void);
static void lvrecov_log_state(void);

/* old mlv_rec interface stuff here */
struct msg_queue *mlv_block_queue = NULL;
/* registry of all other modules CBRs */
static cbr_entry_t registered_cbrs[32];


/* allow modules to set how many frames should be skipped */
void mlv_rec_skip_frames(uint32_t count)
{
    skip_frames = count;
}

/* register a callback function that is called when one of the events specified happens.
   event can be a OR'ed list of the events specified in mlv_rec_interface.h
 */
uint32_t mlv_rec_register_cbr(uint32_t event, event_cbr_t cbr, void *ctx)
{
    if(RAW_IS_RECORDING)
    {
        return 0;
    }
    
    uint32_t ret = 0;
    uint32_t old_int = cli();
    for(int pos = 0; pos < COUNT(registered_cbrs); pos++)
    {
        if(registered_cbrs[pos].cbr == NULL)
        {
            registered_cbrs[pos].event = event;
            registered_cbrs[pos].cbr = cbr;
            registered_cbrs[pos].ctx = ctx;
            ret = 1;
            break;
        }
    }
    sei(old_int);
    
    return ret;
}

/* unregister the specified CBR from all registered events */
uint32_t mlv_rec_unregister_cbr(event_cbr_t cbr)
{
    if(RAW_IS_RECORDING)
    {
        return 0;
    }
    
    uint32_t ret = 0;
    uint32_t old_int = cli();
    for(int pos = 0; (registered_cbrs[pos].cbr != NULL) && (pos < COUNT(registered_cbrs)); pos++)
    {
        /* is this the callback routine to be unregistered? */
        if(registered_cbrs[pos].cbr == cbr)
        {
            /* if so, just shift all entries below one entry up. this keeps a void-less list with all CBRs to improve performance */
            int32_t remaining = COUNT(registered_cbrs) - pos - 1;
            
            registered_cbrs[pos].cbr = NULL;
            
            if(remaining > 0)
            {
                memcpy(&registered_cbrs[pos], &registered_cbrs[pos + 1], remaining * sizeof(cbr_entry_t));
                registered_cbrs[COUNT(registered_cbrs)-1].ctx = NULL;
                ret = 1;
                break;
            }
        }
    }
    sei(old_int);
    
    return ret;
}

/* call registered callbacks for the events specified */
static void mlv_rec_call_cbr(uint32_t event, mlv_hdr_t *hdr)
{
    for(int pos = 0; (registered_cbrs[pos].cbr != NULL) && (pos < COUNT(registered_cbrs)); pos++)
    {
        /* there is still a possible race condition - if a module unregisters it's CBR during this function being called.
           while this is unlikely to ever happen (all current modules register their CBRs upon init and not within a CBR,
           this is still something that should be hardened. locks might be a bit too expensive.
           copying every entry to stack also a bit costly, but will cause other side effects.
        */
        if(registered_cbrs[pos].event & event)
        {
            registered_cbrs[pos].cbr(event, registered_cbrs[pos].ctx, hdr);
        }
    }
}

/* helper to write a MLV block into a FILE* and return if successful */
static int32_t mlv_write_hdr(FILE* f, mlv_hdr_t *hdr)
{
    mlv_rec_call_cbr(MLV_REC_EVENT_BLOCK, hdr);

    uint32_t written = FIO_WriteFile(f, hdr, hdr->blockSize);

    return written == hdr->blockSize;
}

/* return details about allocated slot */
void mlv_rec_get_slot_info(int32_t slot, uint32_t *size, void **address)
{
    if(slot < 0 || slot >= total_slot_count)
    {
        *address = NULL;
        *size = 0;
        return;
    }
    
    *address = slots[slot].ptr;
    *size = slots[slot].size;
}

/* this can be called from anywhere to get a free memory slot. must be submitted using mlv_rec_release_slot() */
int32_t mlv_rec_get_free_slot()
{
    int32_t ret = -1;
    
    for (int i = 0; (i < total_slot_count) && (ret == -1); i++)
    {
        uint32_t old_int = cli();
        if (slots[i].status == SLOT_FREE)
        {
            slots[i].status = SLOT_LOCKED;
            ret = i;
        }
        sei(old_int);
    }
    
    return ret;
}

/* mark a previously with mlv_rec_get_free_slot() allocated slot for being reused or written into the file */
void mlv_rec_release_slot(int32_t slot, uint32_t write)
{
    if(slot < 0 || slot >= total_slot_count)
    {
        return;
    }

    if(write)
    {
        uint32_t old_int = cli();
        slots[slot].status = SLOT_FULL;
        slots[slot].is_meta = 1;
        writing_queue[writing_queue_tail] = slot;
        INC_MOD(writing_queue_tail, COUNT(writing_queue));
        sei(old_int);
    }
    else
    {
        slots[slot].status = SLOT_FREE;
    }
}

/* V10: a slot from mlv_rec_get_free_slot() that is only partly used (mlv_snd's last audio slot of a
 * take): write only its first 'size' bytes (a multiple of 512, for write speed), so the empty rest
 * is not written to the card.  The bytes up to there must end with a block that covers them (a
 * NULL block).  Call before mlv_rec_release_slot(slot, 1).  Returns 1 when done (0: written whole).
 * The writer ends its group of slots
 * after a trimmed one (the slots after it are not contiguous with what is written). */
uint32_t mlv_rec_trim_slot(int32_t slot, uint32_t size)
{
    if(slot < 0 || slot >= total_slot_count || size == 0 || (size & 511) || size >= (uint32_t) slots[slot].size)
    {
        return 0;
    }
    slots[slot].write_size = size;
    return 1;
}

/* set the timestamp relative to recording start */
void mlv_rec_set_rel_timestamp(mlv_hdr_t *hdr, uint64_t timestamp)
{
    hdr->timestamp = timestamp - mlv_start_timestamp;
}

/* queuing of blocks from other modules */
uint32_t mlv_rec_queue_block(mlv_hdr_t *hdr)
{
    mlv_set_timestamp(hdr, mlv_start_timestamp);
    msg_queue_post(mlv_block_queue, (uint32_t) hdr);
    
    return 1;
}

static inline int pre_recording_buffer_full()
{
    /* fixme: not very accurate with variable frame sizes */
    return 
        raw_recording_state == RAW_PRE_RECORDING &&
        frame_count - pre_record_first_frame >= pre_record_num_frames;
}

static inline int pre_recorded_frames()
{
    return (raw_recording_state == RAW_PRE_RECORDING)
        ? frame_count - pre_record_first_frame
        : 0;
}

/* we need to enable crop marks in x5 mode when crop mode 
 * is enabled in presets with real-time correct previews */
int crop_rec_cropmarks()
{
    if (crop_rec_is_enabled() && lv_dispsize == 5)
    {
        if (cam_eos_m)
        {
            /* only for 1080p 3x3 preset for now */
            if (raw_info.width - 72 == 1736 && raw_info.height - 28 == 1160) 
            {
                return 1;
            }
        }
    }

    return 0;
}

/* Film Format frame on the LCD.
 *
 * The generic raw->screen model (lv2raw) assumes the live view is a plain scaled
 * copy of the raw frame.  The crop_rec 1x1 modes are not: the picture is the full
 * readout width, but its vertical scale differs per mode (measured on an EOS M LCD,
 * in the 720x480 layer used by cropmarks).  Measured: x = 720 / readout width;
 *   3:2   1920x1280 : y = 3/8     (LCD shows the centre 16:9 slice)
 *   4:3   2160x1620 : y = 437/1620 (picture is stretched horizontally, ~1.24x)
 *   16:9  2560x1440 : y = 9/32
 *   2.35  3072x1308 : y = 15/64
 * The film window is centred in the readout, so the frame is centred on the screen.
 * Only calibrated for the camera LCD; other outputs use the generic model. */
/* does the current sampling match the film frame's readout?  1:1 / 3x3 frames need square
 * pixels; 1x3 frames need the 1x3 mode (squeeze 1/3: 3 columns binned per pixel) */
static int film_frame_sampling_ok(int f)
{
    if (f <= 0 || f >= COUNT(film_frames))
        return 0;
    if (film_readouts[film_frames[f].readout].bin_x == 3)
        return squeeze_factor > 0.30f && squeeze_factor < 0.36f;
    return squeeze_factor == 1.0f;
}

/* the frame drawn on the screen (CROP MOOD 1x3 included: see crop_rec_film_display_format) */
static int film_display_format(void)
{
    int f = crop_rec_film_display_format();
    if (f <= 0 || f >= COUNT(film_frames))
        f = crop_rec_film_format();
    return f;
}

static int film_frame_possible(void)
{
    /* The EOS M crop_rec presets run in Canon's x5 zoom state (lv_dispsize == 5),
     * so x5 must be accepted here; x10 (focus zoom) is not. */
    return film_display_format() > 0 &&
           (lv_dispsize == 1 || lv_dispsize == 5) &&
           film_frame_sampling_ok(film_display_format()) &&
           (is_LCD_Output() || is_480p_Output() || is_1080i_Full_Output() || is_1080i_Info_Output() ||
            ext_monitor_hdmi /* any other HDMI mode (720p ...): generic placement, not measured */);
}

/* raw rows the recorded window sits higher than the centred frame at 48 fps (958-row readout), negative = up */
#define FILM_48FPS_UP_ROWS_958 (-39)

static int film_frame_rect_res(int f, int res_x, int res_y, int * x, int * y, int * w, int * h)
{

    /* readout width and LCD scale numerator / denominator, from the shared table */
    const struct film_readout * ro = &film_readouts[film_frames[f].readout];
    int rw = ro->w, kn = ro->kn, kd = ro->kd;

    /* frame size in the 720x480 layer: the readout's preview is fit_w wide (720, or 608 for the
     * 1620p one); 1x3 previews are desqueezed by the camera, so the same rule holds for them */
    int fit_w = ro->fit_w;

    /* the narrow readouts are shown in true proportions on the LCD and HDMI 1080i full screen
     * (crop_rec_narrow_fit); the other outputs keep their stretched picture, which other_* describes */
    if (!is_LCD_Output() && !is_1080i_Full_Output() && ro->other_fit_w)
    {
        fit_w = ro->other_fit_w;
        kn = ro->other_kn;
        kd = ro->other_kd;
    }
    /* the LCD preview zoomed in (V10 8mm): its own scale, and the readout centre off the screen centre */
    int cy_line = 240;
    if (is_1080i_Full_Output() && ro->hdmi_cy)
        cy_line = ro->hdmi_cy;
    if (is_LCD_Output() && ro->lcd_kn)
    {
        fit_w = ro->lcd_fit_w;
        kn = ro->lcd_kn;
        kd = ro->lcd_kd;
        cy_line = ro->lcd_cy;
    }
    int nw = res_x * fit_w / rw;
    int nh = res_y * kn / kd;

    /* 48 fps (A35 frames) reads a shorter sensor readout than the 1160-row one the scales above were
     * measured on, and the recorded window sits higher in it.  Measured on the camera: white boxes
     * lined up with the LCD outline at 48 fps and recorded; with the outline moved up 21 rows the
     * recorded box still sat 12 (16:9) and 24 (1.85:1) rows above the frame centre, so 18 more rows up
     * (-39 in total).  2.35:1 (738-row readout) was only 4 rows off, inside the measuring error, so it
     * is left at 0. */
    int dy_rows = 0;
    if (film_frames[f].readout == FILM_RO_3X3)
    {
        int fps = fps_get_current_x1000();
        if (fps > 47000 && fps < 49000 && res_y > 738)
            dy_rows = FILM_48FPS_UP_ROWS_958;
    }

    /* the recorded window's offset from the readout centre (film_readouts dx / dy), as it is in
     * update_cropping_offsets (same clamping) */
    int left_margin = (raw_info.active_area.x1 + 7) & ~7;
    int top_margin  = (raw_info.active_area.y1 + 1) & ~1;
    int cx = left_margin + (max_res_x - res_x) / 2;
    int cy = top_margin  + (max_res_y - res_y) / 2;
    /* and as the recording starts it: on a multiple of 8 columns (raw_video_rec_task, (skip_x + 7) & ~7),
     * up to 7 columns right of skip_x (V10 master chart: 12 sensor px on A35, S16 and 1") */
    int off_x = ((COERCE(cx + ro->dx, left_margin, raw_info.active_area.x2 - res_x) + 7) & ~7) - cx;
    int off_y = COERCE(cy + ro->dy, top_margin,  raw_info.active_area.y2 - res_y) - cy;
    dy_rows += off_y;

    /* Wide (16mm 2.35:1): crop_rec moves the LCD / HDMI 1080i picture left, to centre the frame */
    int pic_x = 0;
    if (film_frames[f].readout == FILM_RO_WIDE && (is_LCD_Output() || is_1080i_Full_Output()))
        pic_x = -FILM_WIDE_PREVIEW_LEFT_PX;

    /* V10 master chart: the measured corrections (film_frame_fixes) */
    const struct film_frame_fix * fx = &film_frame_fixes[film_frames[f].readout];
    int fix_t = 0, fix_b = 0, fix_x = 0;
    if (is_LCD_Output())        { fix_t = fx->lcd_t;  fix_b = fx->lcd_b; }
    if (is_1080i_Full_Output())
    {
        fix_t = fx->hdmi_t; fix_b = fx->hdmi_b;
        /* sensor px -> readout columns (1x3 and 3x3 bin 3 columns) -> layer px */
        int per_col = (ro->bin_x == 3 || film_frames[f].readout == FILM_RO_3X3) ? 3 : 1;
        fix_x = fx->hdmi_dx * fit_w / (rw * per_col);
    }
    /* V10: crop_rec moved the picture to centre the frame on the screen (film_screen_nudges) */
    int nud_x = 0, nud_y = 0;
    if (is_LCD_Output() || is_1080i_Full_Output())
        if (!crop_rec_screen_nudge(&nud_x, &nud_y)) nud_x = nud_y = 0;
    fix_x += nud_x;

    int top = cy_line - nh / 2 + dy_rows * kn / kd + nh * fix_t / 1000 + nud_y;
    int bot = cy_line - nh / 2 + dy_rows * kn / kd + nh + nh * fix_b / 1000 + nud_y;

    *x = N2BM_X(360 - nw / 2 + off_x * fit_w / rw + pic_x + fix_x);
    *y = N2BM_Y(top);
    *w = N2BM_X(nw) - N2BM_X(0);
    *h = N2BM_Y(bot - top) - N2BM_Y(0);
    return 1;
}

static int film_frame_rect(int * x, int * y, int * w, int * h)
{
    if (!film_frame_possible())
        return 0;
    return film_frame_rect_res(film_display_format(), res_x, res_y, x, y, w, h);
}

/* The frame refresh_cropmarks() last handed to the crop marks (same clamping), kept so Kill Global Draw
 * can draw the same black bars when the picture is not a Film Format one (anamorphic, other presets) */
static int cm_valid = 0;
static int cm_x, cm_y, cm_w, cm_h;
static int cm_res_w, cm_res_h;      /* the recorded size the crop marks were placed for */
static int cm_frame = 0;            /* the film frame they were placed for (0 = none) */

/* crop_rec (V10): the frame for the film frame selected now, straight from the format tables, without
 * waiting 0.3-0.6 s for the raw buffer and the crop marks to follow a format change.  The recorded
 * size is the frame's size (height aligned as the recorder aligns it); the readout geometry
 * (raw_info, max_res) is the current one, so this is only done when the new frame uses the same
 * readout as the frame the crop marks were last placed for (no Live View restart in between).
 * Picture area x1..x2, y1..y2, clamped like set_movie_cropmarks().  0 = not possible. */
static int film_align_res_y(int rx, int ry, int max_y);
static int film_format_effective(void);
int mlv_lite_film_rect_direct(int * x1, int * y1, int * x2, int * y2)
{
    if (!film_frame_possible() || !cm_valid || cm_frame <= 0 || cm_frame >= COUNT(film_frames))
        return 0;
    int f = film_display_format();
    if (f <= 0 || f >= COUNT(film_frames) || film_frames[f].readout != film_frames[cm_frame].readout)
        return 0;
    /* the recorded size exactly as refresh_raw_settings() will set it */
    int e = film_format_effective();
    if (e <= 0 || e >= COUNT(film_frames) || !film_frame_sampling_ok(e) || !max_res_x || !max_res_y)
        return 0;
    int fw = film_frames[e].w, fh = film_frames[e].h;
    if (fw > max_res_x) { fh = fh * max_res_x / fw; fw = max_res_x; }
    int rx = fw & ~7;
    int ry = film_align_res_y(rx, fh, max_res_y);
    int x, y, w, h;
    if (!film_frame_rect_res(f, rx, ry, &x, &y, &w, &h))
        return 0;
    x = COERCE(x, os.x0 + 1, os.x_max - 1);
    y = COERCE(y, os.y0 + 2, os.y_max - 2);
    w = COERCE(w, 0, os.x_max - 2 - x);
    h = COERCE(h, 0, os.y_max - 4 - y);
    *x1 = x; *x2 = x + w;
    *y1 = y; *y2 = y + h;
    return 1;
}

/* crop_rec: after a format change, the frame is painted only once the crop marks are placed
 * for the new recorded size (until then they still describe the previous frame) */
int mlv_lite_cropmarks_size(int * w, int * h)
{
    if (!cm_valid)
        return 0;
    *w = cm_res_w;
    *h = cm_res_h;
    return 1;
}

static void refresh_cropmarks()
{
    if ((lv_dispsize > 1 && !crop_rec_cropmarks() && !film_frame_possible()) || lv_dispsize > 5 || raw_rec_should_preview() || !raw_video_enabled)
    {
        reset_movie_cropmarks();
        cm_valid = 0;
    }
    else
    {
        /* not sure how to implement cropmarks in x5 mode in generic way 
         * let's hardcode it for 1080p 3x3 preset for now, the following 
         * values are taken from normal 1080p on 700D and it works */
        if (crop_rec_cropmarks())
        {
            if (is_LCD_Output())
            {
                lv2raw.sx = 2429;
                lv2raw.tx = 82;
                lv2raw.sy = 2440;
                lv2raw.ty = 36;
            }
            if (is_480p_Output())
            {
                lv2raw.sx = 2732;
                lv2raw.tx = -20;
                lv2raw.sy = 3019;
                lv2raw.ty = -34;
            }
            if (is_1080i_Full_Output() || is_1080i_Info_Output())
            {
                lv2raw.sx = 1079;
                lv2raw.tx = -72;
                lv2raw.sy = 1084;
                lv2raw.ty = 36;
            }
        }

        int x = RAW2BM_X(skip_x);
        int y = RAW2BM_Y(skip_y);
        int w = RAW2BM_DX(res_x);
        int h = RAW2BM_DY(res_y);

        /* Film Format: place the frame from the measured per-mode scales */
        film_frame_rect(&x, &y, &w, &h);

        set_movie_cropmarks(x, y, w, h);

        cm_x = COERCE(x, os.x0 + 1, os.x_max - 1);
        cm_y = COERCE(y, os.y0 + 2, os.y_max - 2);
        cm_w = COERCE(w, 0, os.x_max - 2 - cm_x);
        cm_h = COERCE(h, 0, os.y_max - 4 - cm_y);
        cm_res_w = res_x;
        cm_res_h = res_y;
        cm_frame = film_frame_possible() ? film_display_format() : 0;
        cm_valid = 1;
    }
}

static int calc_res_y(int res_x, int max_res_y, int num, int den, float squeeze)
{
    int res_y;
    
    if (squeeze != 1.0f)
    {
        /* image should be enlarged vertically in post by a factor equal to "squeeze" */
        res_y = (int)(roundf(res_x * den / num / squeeze) + 1);
    }
    else
    {
        /* assume square pixels */
        res_y = (res_x * den / num + 1);
    }
    
    res_y = MIN(res_y, max_res_y);

    if (OUTPUT_COMPRESSION)
    {
        /* no W*H alignment restrictions in this case */
        /* just make sure res_y is even */
        return res_y & ~1;
    }

    /* res_x * res_y must be modulo 16 bytes */
    switch (MOD(res_x * BPP / 8, 8))
    {
        case 0:     /* res_x is modulo 8 bytes, so res_y must be even */
            return res_y & ~1;

        case 4:     /* res_x is modulo 4 bytes, so res_y must be modulo 4 as well */
            return res_y & ~3;
        
        case 2:
        case 6:     /* res_x is modulo 2 bytes, so res_y must be modulo 8 */
            return res_y & ~7;

        default:    /* should be unreachable */
            return res_y & ~15;
    }
}

/* same height alignment rules as calc_res_y, for an explicit target height
 * (the rule itself lives in src/film-formats.h so it can be tested on a computer) */
static int film_align_res_y(int rx, int ry, int max_y)
{
    return film_align_height(rx, ry, max_y, BPP, OUTPUT_COMPRESSION);
}

/* The Film Format frame (the black bars around it) only used to be re-evaluated when the raw
 * buffer parameters changed or the ML menu was opened.  After boot the zoom state settles
 * after the last raw update (x1 -> x5), so the bars stayed missing until a menu was opened and
 * closed.  Re-evaluate whenever one of the inputs of refresh_cropmarks() changes.
 * refresh_cropmarks() only sets the frame coordinates; the drawing is done elsewhere. */
static void refresh_cropmarks_if_changed(void)
{
    static int last_sig = INT_MIN;
    int sig = (lv ? 1 : 0)
            | (lv_dispsize << 1)
            | (film_display_format() << 6)
            | (raw_video_enabled ? 1 << 12 : 0)
            | ((is_LCD_Output() ? 1 : 0) << 13)
            | ((is_480p_Output() ? 1 : 0) << 14)
            | ((ext_monitor_hdmi ? 1 : 0) << 5);   /* bit 5: the film frame index (up to 63) uses bits 6..11 */
    sig ^= (res_x * 7 + res_y * 13 + skip_x * 17 + skip_y * 19) << 15;

    if (sig != last_sig)
    {
        last_sig = sig;
        refresh_cropmarks();
    }
}

/* The frame Kill Global Draw keeps on screen: the Film Format frame, or else whatever frame the crop
 * marks were showing (e.g. anamorphic modes) */
static int kill_gd_frame_rect(int * x, int * y, int * w, int * h)
{
    if (film_frame_rect(x, y, w, h))
        return 1;
    if (!cm_valid)
        return 0;
    *x = cm_x; *y = cm_y; *w = cm_w; *h = cm_h;
    return 1;
}

/* Safety net: the Film Format bars can be wiped by Canon after boot (zoom x1/x5 switching).
 * Once Live View has been stable for a moment, check one pixel inside a bar; only if it is
 * not there do the same full redraw that closing a menu does, once.  Opening any menu counts
 * as done (its close redraws). */
/* Look at one pixel inside one of the four bars; 1 if it is not black.
 * full = 0: only the area the crop marks draw in (os rectangle): used while idle.
 * full = 1: the whole bitmap, including the margin that is only visible over HDMI: used by Kill
 *           Global Draw, which draws the bars over all of it.
 * A bar can be thin on one side (e.g. the A35 1.33x frame is almost full height and starts at
 * x = 2 on HDMI), so every bar that is at least 8 pixels wide is tried, left one first. */
/* Put back what belongs under the on-screen recording status (x, y, w, h): transparent where the
 * picture is, black where the frame bars are, and the frame line.  Lets the status be drawn
 * without a box of its own. */
static void status_area_restore(int x, int y, int w, int h)
{
    bmp_fill(COLOR_EMPTY, x, y, w, h);

    /* bars are on screen only with Kill Global Draw while recording, or with Global Draw on */
    if (!((kill_gd && RAW_IS_RECORDING) || get_global_draw()))
        return;

    int fx, fy, fw, fh;
    if (!kill_gd_frame_rect(&fx, &fy, &fw, &fh))
        return;

    int x2 = x + w, y2 = y + h;
    int fx2 = fx + fw, fy2 = fy + fh;
    /* rows above / below the frame: all bar */
    if (y < fy)  bmp_fill(COLOR_BLACK, x, y, w, MIN(y2, fy) - y);
    if (y2 > fy2) bmp_fill(COLOR_BLACK, x, MAX(y, fy2), w, y2 - MAX(y, fy2));
    /* rows level with the frame: bars left and right of it */
    int my1 = MAX(y, fy), my2 = MIN(y2, fy2);
    if (my2 > my1)
    {
        if (x < fx)   bmp_fill(COLOR_BLACK, x, my1, MIN(x2, fx) - x, my2 - my1);
        if (x2 > fx2) bmp_fill(COLOR_BLACK, MAX(x, fx2), my1, x2 - MAX(x, fx2), my2 - my1);
    }
    /* the frame line (FILM_LINE_W px), as draw_film_bars() draws it */
    bmp_draw_rect(COLOR_WHITE, fx - 1, fy - 1, fw + 2, fh + 2);
    if (FILM_LINE_W >= 2)
        bmp_draw_rect(COLOR_WHITE, fx - 2, fy - 2, fw + 4, fh + 4);
}

/* the REC border (drawn later in this file) */
#define REC_BORDER_W 4
static int rec_border_drawn;
static void rec_border_repaint(void);
static void overlay_bars_restore(void);     /* V10, defined further down */

static int film_bars_missing(int full)
{
    int x, y, w, h;

    if (!kill_gd_frame_rect(&x, &y, &w, &h))
        return 0;

    int hdmi = ext_monitor_hdmi;
    int xa = full ? (hdmi ? BMP_W_MINUS : 0) : os.x0;
    int ya = full ? (hdmi ? BMP_H_MINUS : 0) : os.y0;
    int xp = full ? (hdmi ? BMP_W_PLUS : 720) : os.x_max;
    int yp = full ? (hdmi ? BMP_H_PLUS : 480) : os.y_max;
    xp = MIN(xp, BMP_W_PLUS - 1);
    yp = MIN(yp, BMP_H_PLUS - 1);

    /* The red REC border is on the screen's outer 4 px, over the bars: keep the probes off it.
     * S16 2.35:1 on the LCD leaves an 8 px bar on the right, whose middle (x 716) is under the
     * border: red is "not black", so the bars were drawn again (over the border and the recording
     * icon) every 500 ms: both flashed twice a second while recording */
    if (rec_border_drawn)
    {
        xa += REC_BORDER_W; ya += REC_BORDER_W;
        xp -= REC_BORDER_W; yp -= REC_BORDER_W;
    }

    if (!full)
    {
        /* idle (Live View info bars on screen): probe only the first wide bar, as before */
        if (x - xa >= 8)
            return bmp_getpixel((xa + x) / 2, y + h / 2) != COLOR_BLACK;           /* left   */
        if (xp - (x + w) >= 8)
            return bmp_getpixel((x + w + xp) / 2, y + h / 2) != COLOR_BLACK;       /* right  */
        if (y - ya >= 8)
            return bmp_getpixel(x + w / 2, (ya + y) / 2) != COLOR_BLACK;           /* top    */
        if (yp - (y + h) >= 8)
            return bmp_getpixel(x + w / 2, (y + h + yp) / 2) != COLOR_BLACK;       /* bottom */
        return 0;
    }

    /* Kill Global Draw while recording: check every bar that is wide enough, not just the
     * first: the top and bottom strips can be wiped while the side bars stay (16mm, 2/3") */
    if (x - xa >= 8 &&
        bmp_getpixel((xa + x) / 2, y + h / 2) != COLOR_BLACK) return 1;            /* left   */
    if (xp - (x + w) >= 8 &&
        bmp_getpixel((x + w + xp) / 2, y + h / 2) != COLOR_BLACK) return 1;        /* right  */
    if (y - ya >= 8 &&
        bmp_getpixel(x + w / 2, (ya + y) / 2) != COLOR_BLACK) return 1;            /* top    */
    if (yp - (y + h) >= 8 &&
        bmp_getpixel(x + w / 2, (y + h + yp) / 2) != COLOR_BLACK) return 1;        /* bottom */
    return 0;
}

static void film_frame_settle_redraw(void)
{
    static int done = 0;
    static int t_start = 0;

    if (gui_menu_shown())
    {
        done = 1;
        t_start = 0;
        return;
    }

    if (!lv || !film_frame_possible())
    {
        done = 0;
        t_start = 0;
        return;
    }

    if (done)
        return;

    if (!RAW_IS_IDLE || !liveview_display_idle())
    {
        t_start = 0;
        return;
    }

    int now = get_ms_clock();
    if (!t_start)
    {
        t_start = now;
        return;
    }

    if (now - t_start > 1500)
    {
        done = 1;
        if (film_bars_missing(0))
            redraw();
    }
}

/* fixme: called from many tasks */
static REQUIRES(LiveViewTask)
void update_cropping_offsets()
{
    /* fixme: left_margin duplicate */
    int left_margin = (raw_info.active_area.x1 + 7) & ~7;
    int top_margin  = (raw_info.active_area.y1 + 1) & ~1;

    int sx = left_margin + (max_res_x - res_x) / 2;
    int sy = top_margin  + (max_res_y - res_y) / 2;

    if (FRAMING_PANNING)
    {
        sx += frame_offset_x;
        sy += frame_offset_y;
    }
    else if (FRAMING_CENTER && lv_dispsize > 1 && !crop_rec_is_enabled())
    {
        /* try to center the recording window on the YUV frame */
        int delta_x, delta_y;
        int ok = focus_box_get_raw_crop_offset(&delta_x, &delta_y);
        if (ok)
        {
            sx = COERCE(sx - delta_x, raw_info.active_area.x1, raw_info.active_area.x2 - res_x);
            sy = COERCE(sy - delta_y, raw_info.active_area.y1, raw_info.active_area.y2 - res_y);
        }
    }

    /* film frames: the recorded window sits where the frame is centred on the sensor, which for
     * some readouts is not the readout centre (dx / dy, measured); kept inside the active area */
    int film_f = film_format_effective();
    if (film_f > 0 && film_frame_sampling_ok(film_f) && !FRAMING_PANNING)
    {
        const struct film_readout * fro = &film_readouts[film_frames[film_f].readout];
        sx = COERCE(sx + fro->dx, left_margin, raw_info.active_area.x2 - res_x);
        sy = COERCE(sy + fro->dy - film_readout_extra_rows(film_frames[film_f].readout) / 2, top_margin,  raw_info.active_area.y2 - res_y);
    }

    skip_x = sx;
    skip_y = sy;
    
    refresh_cropmarks();
    
    /* mv640crop needs this to center the recorded image */
    if (is_movie_mode() && video_mode_resolution == 2 && video_mode_crop)
    {
        skip_x = skip_x + 51;
        skip_y = skip_y - 6;
    }
}

static REQUIRES(settings_sem)
void update_resolution_params()
{
    /* max res X */
    /* make sure we don't get dead pixels from rounding */
    int left_margin  = (raw_info.active_area.x1 + 7) & ~7;   /* ceil rounding to multiple of 8 pixels */
    int right_margin = (raw_info.active_area.x2 + 0) & ~7;   /* floor rounding */
    int max = (right_margin - left_margin);
    
    /* max image width is modulo 2 bytes and 8 pixels */
    /* (EDMAC requires W x H to be modulo 16 bytes) */
    /* (processing tools require W modulo 8 pixels for struct raw_pixblock) */
    
    max_res_x = max;
    
    /* max res Y */
    max_res_y = raw_info.jpeg.height & ~1;

    /* squeeze factor */
    int sampling_x   = raw_capture_info.binning_x + raw_capture_info.skipping_x;
    int sampling_y   = raw_capture_info.binning_y + raw_capture_info.skipping_y;

    squeeze_factor = sampling_y * 1.0 / sampling_x;

    /* res X */
    res_x = MIN(resolution_presets_x[resolution_index_x] + res_x_fine, max_res_x);

    /* res Y */
    int num = aspect_ratio_presets_num[aspect_ratio_index];
    int den = aspect_ratio_presets_den[aspect_ratio_index];
    res_y = calc_res_y(res_x, max_res_y, num, den, squeeze_factor);

    /* Film Format override (square pixels, or 1x3 for the 1x3 frames) */
    int film_idx = film_format_effective();
    if (film_idx > 0 && film_frame_sampling_ok(film_idx))
    {
        int fw = film_frames[film_idx].w;
        int fh = film_frames[film_idx].h;

        if (fw > max_res_x)
        {
            /* current video mode is too small: shrink, keeping the aspect ratio */
            fh = fh * max_res_x / fw;
            fw = max_res_x;
        }

        /* multiple of 8 (raw_pixblock); every film frame is already a multiple of 16, except the
         * full-width CROP MOOD frames (1736, as in the original Crop Mood presets) and the A35 crops
         * (1704, V10: centred on the 3x3 readout) */
        res_x = fw & ~7;
        res_y = film_align_res_y(res_x, fh, max_res_y);
    }

    if (!OUTPUT_COMPRESSION)
    {
        /* check EDMAC restrictions (W * H multiple of 16 bytes) */
        ASSERT((res_x * BPP / 8 * res_y) % 16 == 0);
    }

    /* frame size */
    /* should be multiple of 512, so there's no write speed penalty (see http://chdk.setepontos.com/index.php?topic=9970 ; confirmed by benchmarks) */
    /* let's try 64 for EDMAC alignment */
    /* 64 at the front for the VIDF header */
    /* 4 bytes after for checking EDMAC operation */
    int frame_size_padded = (VIDF_HDR_SIZE + (res_x * res_y * BPP/8) + 4 + 511) & ~511;
    
    /* frame size without padding */
    /* must be multiple of 4 */
    frame_size_uncompressed = res_x * res_y * BPP/8;
    ASSERT(frame_size_uncompressed % 4 == 0);
    
    max_frame_size = frame_size_padded;

    if (OUTPUT_COMPRESSION)
    {
        /* assume the compressed output will not exceed uncompressed frame size */
        /* max frame size for the lossless routine also has unusual alignment requirements */
        if (max_frame_size > 10*1024*1024)
        {
            /* at very high resolutions, restricting compressed frame size to 85%
             * (relative to uncompressed size) will help allocating more buffers */
            max_frame_size = (max_frame_size / 100 * 85) & ~4095;
        }
        else
        {
            max_frame_size &= ~4095;
        }
    }

    update_cropping_offsets();
}

static char* guess_aspect_ratio(int res_x, int res_y)
{
    static char msg[20];
    int best_num = 0;
    int best_den = 0;
    float ratio = (float)res_x / res_y;
    float minerr = 100;
    /* common ratios that are expressed as integer numbers, e.g. 3:2, 16:9, but not 2.35:1 */
    static int common_ratios_x[] = {1, 2, 3, 4, 5, 3, 4, 16, 5, 5};
    static int common_ratios_y[] = {1, 1, 1, 1, 1, 2, 3, 9,  4, 3};
    for (int i = 0; i < COUNT(common_ratios_x); i++)
    {
        int num = common_ratios_x[i];
        int den = common_ratios_y[i];
        float err = ABS((float)num / den - ratio);
        if (err < minerr)
        {
            minerr = err;
            best_num = num;
            best_den = den;
        }
    }
    
    if (minerr < 0.05)
    {
        int h = calc_res_y(res_x, max_res_y, best_num, best_den, squeeze_factor);
        /* if the difference is 1 pixel, consider it exact */
        char* qualifier = ABS(h - res_y) > 1 ? "almost " : "";
        snprintf(msg, sizeof(msg), "%s%d:%d", qualifier, best_num, best_den);
    }
    else if (ratio > 1)
    {
        int r = (int)roundf(ratio * 100);
        /* is it 2.35:1 or 2.353:1? */
        int h = calc_res_y(res_x, max_res_y, r, 100, squeeze_factor);
        char* qualifier = ABS(h - res_y) > 1 ? "almost " : "";
        if (r%100) snprintf(msg, sizeof(msg), "%s%d.%02d:1", qualifier, r/100, r%100);
    }
    else
    {
        int r = (int)roundf((1/ratio) * 100);
        int h = calc_res_y(res_x, max_res_y, 100, r, squeeze_factor);
        char* qualifier = ABS(h - res_y) > 1 ? "almost " : "";
        if (r%100) snprintf(msg, sizeof(msg), "%s1:%d.%02d", qualifier, r/100, r%100);
    }
    return msg;
}

static int count_free_slots()
{
    int free_slots = 0;
    for (int i = 0; i < total_slot_count; i++)
        if (slots[i].status == SLOT_FREE)
            free_slots++;
    return free_slots;
}

static int get_estimated_compression_ratio()
{
    if (OUTPUT_COMPRESSION == 0)
    {
        /* no compression (100%) */
        return 100;
    }

    if (measured_compression_ratio)
    {
        /* we have a measurement from a recent frame */
        return measured_compression_ratio;
    }

    /* reasonable defaults */
    switch (output_format)
    {
        case OUTPUT_14BIT_LOSSLESS:
            return 60;
        case OUTPUT_12BIT_LOSSLESS:
            return 52;
        default:
            /* handle possible overflows from old config */
            output_format = OUTPUT_AUTO_BIT_LOSSLESS;
            return 50;
    }
    
    /* should be unreachable */
    ASSERT(0);
    return 0;
}

static int predict_frames(int write_speed, int available_slots)
{
    int fps = fps_get_current_x1000();
    if (fps == 0)
        return INT_MAX;

    int avg_frame_size = (OUTPUT_COMPRESSION)
         ? frame_size_uncompressed / 100 * get_estimated_compression_ratio()
         : max_frame_size;
    int capture_speed = avg_frame_size / 1000 * fps;
    int buffer_fill_speed = capture_speed - write_speed;

    if (buffer_fill_speed <= 0)
        return INT_MAX;
    
    float buffer_fill_time = available_slots * avg_frame_size / (float) buffer_fill_speed;
    int frames = buffer_fill_time * fps / 1000;
    return frames;
}

/* Same idea as predict_frames, for the recording-time pill.
 * In lossless modes every captured frame is shrunk to its compressed size and the memory
 * it gives back is handed to the next slot (see shrink_slot), so a free slot holds about
 * max_frame_size / compressed_size frames, not one.  predict_frames counts one frame per
 * slot, which underestimates the time left by roughly that factor.  Here the memory is
 * counted in bytes, and the ratio is the smoothed one. */
static int predict_frames_pill(int write_speed, int free_slots)
{
    int fps = fps_get_current_x1000();
    if (fps == 0)
        return INT_MAX;

    int avg_frame_size;
    float free_bytes;
    if (OUTPUT_COMPRESSION)
    {
        int ratio = pill_compression_ratio ? pill_compression_ratio : get_estimated_compression_ratio();
        avg_frame_size = frame_size_uncompressed / 100 * ratio;
        free_bytes = (float) free_slots * max_frame_size;
    }
    else
    {
        avg_frame_size = max_frame_size;
        free_bytes = (float) free_slots * max_frame_size;
    }

    int buffer_fill_speed = avg_frame_size / 1000 * fps - write_speed;
    if (buffer_fill_speed <= 0)
        return INT_MAX;

    float frames = free_bytes / (float) buffer_fill_speed * fps / 1000;
    if (frames > 100000)
        return INT_MAX;
    return (int) frames;
}

/* how many frames can we record with current settings, without dropping? */
static char* guess_how_many_frames()
{
    if (!measured_write_speed) return "";

    /* assume some variation around the measured value */
    int write_speed    = measured_write_speed * 1024 / 100 * 1024;
    int write_speed_lo = measured_write_speed * 1024 / 100 * 1024 / 100 * 95;
    int write_speed_hi = measured_write_speed * 1024 / 100 * 1024 / 100 * 105;

    int f_lo = predict_frames(write_speed_lo / 100 * 97, valid_slot_count);
    int f_hi = predict_frames(write_speed_hi / 100 * 97, valid_slot_count);
    
    static char msg[50];
    if (f_lo < 5000)
    {
        f_hi = MIN(f_hi, 10000);
        write_speed = (write_speed * 10 + 512 * 1024) / (1024 * 1024);
        if (f_lo != f_hi)
            snprintf(msg, sizeof(msg), "Expect %d-%d frames at %d.%dMB/s.", f_lo, f_hi, write_speed / 10, write_speed % 10);
        else
            snprintf(msg, sizeof(msg), "Expect around %d frames at %d.%dMB/s.", f_lo, write_speed / 10, write_speed % 10);
    }
    else
    {
        snprintf(msg, sizeof(msg), "Continuous recording OK.");
    }
    
    return msg;
}

static MENU_UPDATE_FUNC(write_speed_update)
{
    int fps = fps_get_current_x1000();
    int speed = (res_x * res_y * BPP/8 / 1024) * fps / 1024
        * get_estimated_compression_ratio() / 100 / 10;
    int ok = speed < measured_write_speed;
    speed /= 10;

    if (max_frame_size % 512)
    {
        MENU_SET_WARNING(MENU_WARN_ADVICE, "Frame size not multiple of 512 bytes!");
    }
    else
    {
        char compress[8];
        snprintf(compress, sizeof(compress),
            OUTPUT_COMPRESSION ? " (%d%%)" : "",
            get_estimated_compression_ratio(), 0
        );
        if (fps != 0)
        {
            MENU_SET_WARNING(ok ? MENU_WARN_INFO : MENU_WARN_ADVICE,
                "%d.%d MB/s, %dx%s, %d.%03dp%s. %s",
                speed/10, speed%10,
                valid_slot_count, format_memory_size(max_frame_size),
                fps/1000, fps%1000,
                compress, guess_how_many_frames()
            );
        }
    }
}

/* for lossless compression: on recording start/stop, in standby
 * we configure this in standby to estimate compression ratio
 * when BPP_D is 14, it will restore default settings */
static REQUIRES(settings_sem)
void setup_bit_depth_digital_gain(int force_off)
{
    static int prev_bpp_d = 0;
    int bpp_d = BPP_D;

    if (RAW_IS_IDLE && (lv_dispsize == 10 || get_halfshutter_pressed()))
    {
        /* undo bit depth setup while focusing */
        bpp_d = 14;
    }

    if (force_off)
    {
        bpp_d = 14;
    }

    if (bpp_d != prev_bpp_d)
    {
        int div = 1 << (14 - bpp_d);
        raw_lv_request_digital_gain(bpp_d == 14 ? 0 : 4096 / div);
#ifdef CONFIG_EOSM
        if (bpp_d != 14 || prev_bpp_d != 0)
            wait_lv_frames(1);
#else
        wait_lv_frames(2);
#endif
        prev_bpp_d = bpp_d;
    }
}

/* called when starting to record */
static REQUIRES(settings_sem)
void setup_bit_depth()
{
    raw_lv_request_bpp(BPP);
    setup_bit_depth_digital_gain(0);
}

/* called when recording ends, or when raw video is turned off */
static REQUIRES(settings_sem)
void restore_bit_depth()
{
    raw_lv_request_bpp(14);
    setup_bit_depth_digital_gain(1);
}

static void measure_compression_ratio()
{
    ASSERT(RAW_IS_IDLE);

    /* compress the current frame to estimate the ratio */
    /* assume we have at least one valid slot */
    /* note: we have the shooting memory pre-allocated while idle */
    if (valid_slot_count == 0)
    {
        /* no valid buffers yet? */
        return;
    }
    
    ASSERT(slots[0].ptr);
    ASSERT(fullsize_buffers[0]);

    slots[0].status = SLOT_CAPTURING;

    msg_queue_post(compress_mq, INT_MAX);
    msg_queue_post(compress_mq, 1 << 16);
    msg_queue_post(compress_mq, INT_MIN);

    /* compression ratio will be updated in compress_task */
    while (slots[0].status == SLOT_CAPTURING)
    {
        msleep(10);
    }

    /* fixme: may not succeed from the first try (allow some retries) */
    //ASSERT(measured_compression_ratio);
}

static int setup_buffers();

static EXCLUDES(settings_sem)
void refresh_raw_settings(int force)
{
    if (!lv) return;
    
    if (!RAW_IS_IDLE) return;

    /* avoid blocking on wait_lv_frames() while ML menu is open (Movie tab redraw) */
    if (gui_menu_shown()) return;

    take_semaphore(settings_sem, 0);

    /* if we got the semaphore before raw_rec_task started, all fine */
    /* if we got it afterwards, RAW_IS_IDLE is no longer true => stop */
    /* raw_rec_task is unable to change the state while we have the semaphore */
    if (!RAW_IS_IDLE) goto end;

    /* autodetect the resolution (update 4 times per second) */
    static int aux = INT_MIN;
    static int aux2 = INT_MIN;
    if (force || should_run_polling_action(250, &aux))
    {
        if (raw_update_params())
        {
            update_resolution_params();
            setup_buffers();
            setup_bit_depth_digital_gain(0);

            /* update compression ratio once every 2 seconds */
            if (OUTPUT_COMPRESSION && compress_mq && should_run_polling_action(2000, &aux2))
            {
                measure_compression_ratio();
            }
        }
    }

end:
    give_semaphore(settings_sem);
}

static int calc_crop_factor()
{
    int sensor_res_x = raw_capture_info.sensor_res_x;
    int camera_crop  = raw_capture_info.sensor_crop;
    int sampling_x   = raw_capture_info.binning_x + raw_capture_info.skipping_x;

    if (res_x == 0) return 0;
    return camera_crop * (sensor_res_x / sampling_x) / res_x;
}

/* forward reference */
static struct menu_entry raw_video_menu[];

static MENU_UPDATE_FUNC(raw_main_update)
{
    // reset_movie_cropmarks if raw_rec is disabled
    refresh_cropmarks();
    
    if (!raw_video_enabled) return;
    
    refresh_raw_settings(0);

    if (!RAW_IS_IDLE)
    {
        MENU_SET_VALUE(RAW_IS_RECORDING ? "Recording..." : RAW_IS_PREPARING ? "Starting..." : RAW_IS_FINISHING ? "Stopping..." : "err");
        MENU_SET_ICON(MNI_RECORD, 0);
    }
    else
    {
        MENU_SET_VALUE("ON, %dx%d", res_x, res_y);
        int crop_factor = calc_crop_factor();
        if (crop_factor) MENU_SET_RINFO("%s%d.%02dx", FMT_FIXEDPOINT2( crop_factor ));
    }

    write_speed_update(entry, info);
}

static MENU_UPDATE_FUNC(preview_mode_update)
{
    /* hide preview toggle option when preview isn't set to real-time */
    raw_video_menu[0].children[4].shidden = (!PREVIEW_CANON);
}

static MENU_UPDATE_FUNC(aspect_ratio_update_info)
{
    if (squeeze_factor == 1.0f)
    {
        char* ratio = guess_aspect_ratio(res_x, res_y);
        MENU_SET_HELP("%dx%d (%s).", res_x, res_y, ratio);

        if (!streq(ratio, info->value))
        {
            /* aspect ratio different from requested value? */
            MENU_SET_RINFO("%s", ratio);
        }
    }
    else
    {
        int num = aspect_ratio_presets_num[aspect_ratio_index];
        int den = aspect_ratio_presets_den[aspect_ratio_index];
        int sq100 = (int)roundf(squeeze_factor*100);
        int res_y_corrected = calc_res_y(res_x, max_res_y*squeeze_factor, num, den, 1.0f);
        MENU_SET_HELP("%dx%d. Stretch by %s%d.%02dx to get %dx%d (%s) in post.", res_x, res_y, FMT_FIXEDPOINT2(sq100), res_x, res_y_corrected, aspect_ratio_choices[aspect_ratio_index]);
    }
}

static MENU_UPDATE_FUNC(resolution_update)
{
    if (!raw_video_enabled || !lv)
    {
        MENU_SET_WARNING(MENU_WARN_NOT_WORKING, "Enable RAW video first.");
        MENU_SET_VALUE("N/A");
        return;
    }
    
    refresh_raw_settings(1);

    MENU_SET_VALUE("%dx%d", res_x, res_y);
    if (film_format_effective() > 0)
        MENU_SET_WARNING(MENU_WARN_ADVICE, "Overridden by Film Format.");
    int crop_factor = calc_crop_factor();
    if (crop_factor) MENU_SET_RINFO("%s%d.%02dx", FMT_FIXEDPOINT2( crop_factor ));

    int selected_x = resolution_presets_x[resolution_index_x] + res_x_fine;
    
    if (selected_x > max_res_x)
    {
        MENU_SET_HELP("%d is not possible in current video mode (max %d).", selected_x, max_res_x);
    }
    else
    {
        aspect_ratio_update_info(entry, info);
    }

    write_speed_update(entry, info);
    
    if (!get_menu_edit_mode())
    {
        int len = strlen(info->help);
        if (len < 20)
        {
            snprintf(info->help + len, MENU_MAX_HELP_LEN - len,
                " Fine-tune with LEFT/RIGHT or top scrollwheel."
            );
        }
    }
}

static MENU_SELECT_FUNC(resolution_change_fine_value)
{
    if (!raw_video_enabled || !lv)
    {
        return;
    }
    
    if (get_menu_edit_mode()) {
        /* pickbox: select a preset */
        resolution_index_x = COERCE(resolution_index_x + delta, 0, COUNT(resolution_presets_x) - 1);
        res_x_fine = 0;
        return;
    }
    
    /* fine-tune resolution in small increments */
    int cur_res = ((resolution_presets_x[resolution_index_x] + res_x_fine) + 15) & ~15;
    cur_res = COERCE(cur_res + delta * 16, resolution_presets_x[0], max_res_x); 

    /* select the closest preset */
    int max_delta = INT_MAX;
    for (int i = 0; i < COUNT(resolution_presets_x); i++)
    {
        int preset_res = resolution_presets_x[i];
        int delta = MAX(cur_res * 1024 / preset_res, preset_res * 1024 / cur_res);
        if (delta < max_delta)
        {
            resolution_index_x = i;
            max_delta = delta;
        }
    }
    res_x_fine = cur_res - resolution_presets_x[resolution_index_x];
}

static MENU_UPDATE_FUNC(aspect_ratio_update)
{
    if (!raw_video_enabled || !lv)
    {
        MENU_SET_WARNING(MENU_WARN_NOT_WORKING, "Enable RAW video first.");
        MENU_SET_VALUE("N/A");
        return;
    }
    
    refresh_raw_settings(0);

    if (film_format_effective() > 0)
    {
        MENU_SET_WARNING(MENU_WARN_ADVICE, "Overridden by Film Format.");
        write_speed_update(entry, info);
        return;
    }

    int num = aspect_ratio_presets_num[aspect_ratio_index];
    int den = aspect_ratio_presets_den[aspect_ratio_index];
    int selected_y = calc_res_y(res_x, max_res_y, num, den, squeeze_factor);
    
    if (selected_y > max_res_y + 2)
    {
        char* ratio = guess_aspect_ratio(res_x, res_y * squeeze_factor);
        MENU_SET_VALUE(ratio);
        MENU_SET_HELP("Could not get %s. Max vertical resolution: %d.", aspect_ratio_choices[aspect_ratio_index], res_y);
    }
    else
    {
        aspect_ratio_update_info(entry, info);
    }
    write_speed_update(entry, info);
}

static MENU_UPDATE_FUNC(output_format_update)
{
    refresh_raw_settings(0);

    switch (output_format)
    {
        case OUTPUT_14BIT_NATIVE:
            break;
        case OUTPUT_12BIT_UNCOMPRESSED:
            MENU_SET_RINFO("85%%");
            break;
        case OUTPUT_10BIT_UNCOMPRESSED:
            MENU_SET_RINFO("70%%");
            break;
        default:
            MENU_SET_RINFO("~%d%%", get_estimated_compression_ratio());
            break;
    }

    if (output_format >= OUTPUT_14BIT_LOSSLESS)
    {
        if (!analog_gain_is_acive())
        {
            MENU_SET_VALUE("%d-bit lossless", BPP_D);
        }
        
        if (analog_gain_is_acive() || crop_rec_is_enabled())
        {
            MENU_SET_VALUE("%d-bit lossless", analog_gain_is_acive() == 1 ? 12 :
                                              analog_gain_is_acive() == 2 ? 11 :
                                              analog_gain_is_acive() == 3 ? 10 : 14);
        }

        if (!raw_digital_gain_ok() && !analog_gain_is_acive() && !crop_rec_is_enabled())
        {
            MENU_SET_WARNING(MENU_WARN_NOT_WORKING, "Lossless 8...12-bit not working in video modes with increased resolution.");
        }
        
        if (analog_gain_is_acive() || crop_rec_is_enabled())
        {
            MENU_SET_WARNING(MENU_WARN_ADVICE, "Use 14...10-bit Lossless from crop mode submenu.");
        }
    }
}

static int pre_record_calc_max_frames(int slot_count)
{
    /* reserve at least 10 frames for buffering 
     * but no more than half of available RAM */
    int max_frames = MAX(slot_count / 2, slot_count - 10);

    /* if resolution is very high, reserve more, to avoid running out of steam */
    /* heuristic: reserve enough to get 500 frames with 90% of the measured write speed */
    /* but not more than half of available memory */
    int assumed_write_speed = measured_write_speed  * 1024 / 100 * 1024 * 9 / 10;
    while (max_frames > slot_count / 2 &&
        predict_frames(assumed_write_speed, slot_count - max_frames) < 500)
    {
        max_frames--;
    }

    /* if we only have to save the pre-recorded frames,
     * we can simply use the entire buffer for pre-recording
     * (one frame is required for capturing)
     */
    if (rec_trigger == REC_TRIGGER_HALFSHUTTER_PRE_ONLY)
    {
        max_frames = slot_count - 1;
    }

    ASSERT(max_frames > 0);
    return max_frames;
}

static int pre_record_calc_num_frames(int slot_count, int max_frames)
{
    int requested_seconds = pre_record;
    int requested_frames = (requested_seconds * fps_get_current_x1000() + 500) / 1000;
    return COERCE(requested_frames, 1, max_frames);
}

static MENU_UPDATE_FUNC(pre_recording_update)
{
    MENU_SET_VALUE(
        pre_record ? "%d second%s" : "OFF",
        pre_record, pre_record == 1 ? "" : "s"
    );

    if (rec_trigger == REC_TRIGGER_HALFSHUTTER_PRE_ONLY && !pre_record)
    {
        MENU_SET_VALUE("1 frame");
        MENU_SET_ENABLED(1);
        MENU_SET_WARNING(MENU_WARN_INFO, "Half-shutter trigger uses pre-recording internally.");
    }

    int slot_count = valid_slot_count;
    if (slot_count)
    {
        int max_frames = pre_record_calc_max_frames(slot_count);
        int pre_frames = pre_record_calc_num_frames(slot_count, max_frames);
        if (pre_frames == max_frames)
        {
            int fps = fps_get_current_x1000();
            if (fps != 0)
            {
                int total_sec = (slot_count * 1000 * 10 + fps/2) / fps;
                int pre_sec   = (pre_frames * 1000 * 10 + fps/2) / fps;
                MENU_SET_RINFO("max %d.%d", pre_sec/10, pre_sec%10);
                MENU_SET_WARNING(
                    MENU_WARN_INFO,
                    "Using %d.%ds (%d frames) out of %d.%ds (%d frames) for pre-recording.",
                    pre_sec/10, pre_sec%10, pre_frames,
                    total_sec/10, total_sec%10, slot_count
                );
            }
        }
    }
}

static MENU_UPDATE_FUNC(h264_proxy_update)
{
    if (h264_proxy_menu)
    {
        if (lv_dispsize == 5)
        {
            MENU_SET_WARNING(MENU_WARN_NOT_WORKING, "Not compatible with x5 zoom.");
        }

        /* fixme: duplicate code */
        int default_width  = 2080;
        int default_height = video_mode_fps <= 30 ? 2080 : 692;

        if (raw_info.width > default_width)
        {
            MENU_SET_WARNING(MENU_WARN_NOT_WORKING, "Not working in video modes with broken preview.");
        }

        if (raw_info.height > default_height)
        {
            MENU_SET_WARNING(MENU_WARN_ADVICE, "Framing in H.264 is not accurate in modes with higher vertical resolution.");
        }

        if (get_shooting_card()->drive_letter[0] == 'A')
        {
            MENU_SET_WARNING(MENU_WARN_ADVICE, "For best performance, record H.264 on SD. RAW is always saved on CF.");
        }
    }
}

static inline int use_h264_proxy()
{
    if (!h264_proxy_menu)
    {
        return 0;
    }

    if (lv_dispsize == 5)
    {
        return 0;
    }

    int default_width  = 2080;
    if (raw_info.width > default_width)
    {
        return 0;
    }

    /* no known contraindications */
    return 1;
}

/* flags from raw.c to let mlv_lite free buffers and reallocate when needed */
extern int allocating_new_buffer_is_needed;
extern int mlv_lite_reallocate_please;

static void * alloc_fullsize_buffer(struct memSuite * mem_suite, int fullres_buf_size)
{
    void * best_buffer = 0;
    int min_wasted_space = INT_MAX;

    if(mem_suite)
    {
        /* use all chunks larger than max_frame_size for recording */
        struct memChunk * chunk = GetFirstChunkFromSuite(mem_suite);
        while(chunk)
        {
            int size = GetSizeOfMemoryChunk(chunk);
            intptr_t ptr = (intptr_t) GetMemoryAddressOfMemoryChunk(chunk);

            /* pick the buffer with the least amount of wasted space */
            if (size >= fullres_buf_size)
            {
                int wasted = (size - fullres_buf_size - 64) % max_frame_size;
                if (wasted < min_wasted_space)
                {
                    /* found a better one */ 
                    best_buffer = (void *) ptr;
                    min_wasted_space = wasted;
                }
            }

            /* next chunk */
            chunk = GetNextMemoryChunk(mem_suite, chunk);
        }
    }

    if (best_buffer)
    {
        printf("Using double-buffering (frame size %s", format_memory_size(max_frame_size));
        printf(", wasted %s).\n", format_memory_size(min_wasted_space));
    }

    return best_buffer;
}

static REQUIRES(settings_sem)
void add_reserved_slots(void * ptr, int n)
{
    /* each group has some additional (empty) slots,
     * to be used when frames are compressed
     * (we don't know the compressed size in advance,
     * so we'll resize them on the fly) */
    for (int i = 0; i < n && total_slot_count < COUNT(slots); i++)
    {
        slots[total_slot_count].ptr = ptr;
        slots[total_slot_count].size = 0;
        slots[total_slot_count].write_size = 0;
        slots[total_slot_count].status = SLOT_RESERVED;
        total_slot_count++;
    }
}

static REQUIRES(settings_sem)
int add_mem_suite(struct memSuite * mem_suite, int chunk_index, int max_frame_size, int fullres_buf_size)
{
    if(mem_suite)
    {
        /* use all chunks larger than max_frame_size for recording */
        struct memChunk * chunk = GetFirstChunkFromSuite(mem_suite);
        while(chunk)
        {
            int size = GetSizeOfMemoryChunk(chunk);
            intptr_t ptr = (intptr_t) GetMemoryAddressOfMemoryChunk(chunk);

            /* already used for a full-size buffer? */
            if ((void*)ptr == fullsize_buffers[0])
            {
                ptr += fullres_buf_size;
                size -= fullres_buf_size;
                printf("%x: %s after full-res buffer.\n", ptr, format_memory_size(size));
            }

            /* align pointer at 64 bytes */
            intptr_t ptr_raw = ptr;
            ptr   = (ptr + 63) & ~63;
            size -= (ptr - ptr_raw);

            /* fit as many frames as we can */
            int group_size = 0;
            while (size >= max_frame_size && total_slot_count < COUNT(slots))
            {
                slots[total_slot_count].ptr = (void*) ptr;
                slots[total_slot_count].status = SLOT_FREE;
                slots[total_slot_count].size = max_frame_size;
                slots[total_slot_count].write_size = 0;

                /* fixme: duplicate code (shrink_slot, frame_size_uncompressed etc) */
                slots[total_slot_count].payload_size = 
                    (OUTPUT_COMPRESSION) ? max_frame_size - VIDF_HDR_SIZE - 4
                                         : frame_size_uncompressed ;
                int checked_size = (slots[total_slot_count].payload_size + VIDF_HDR_SIZE + 4 + 511) & ~511;
                ASSERT(checked_size == slots[total_slot_count].size);

                ptr += max_frame_size;
                size -= max_frame_size;
                group_size += max_frame_size;
                total_slot_count++;
                valid_slot_count++;
                //printf("slot #%d: %x\n", total_slot_count, ptr);

                /* split the group at 32M-512K */
                /* (after this number, write speed decreases) */
                /* (CFDMA can write up to FFFF sectors at once) */
                /* (FFFE just in case) */
                if (group_size + max_frame_size > 0xFFFE * 512)
                {
                    /* insert a small gap to split the group here */
                    add_reserved_slots((void*)ptr, group_size / max_frame_size);
                    ptr += 64;
                    size -= 64;
                    group_size = 0;
                }
            }
        
            add_reserved_slots((void*)ptr, group_size / max_frame_size);

            /* next chunk */
            chunk = GetNextMemoryChunk(mem_suite, chunk);
        }
    }
    
    return chunk_index;
}

static REQUIRES(settings_sem)
void reset_buffer_slots()
{
    /* drop slot layout but keep Canon memory suites for a fast record restart */
    configured_max_frame_size = 0;
    configured_fullres_buf_size = 0;
    configured_pre_recording_settings = 0;
    total_slot_count = 0;
    valid_slot_count = 0;
    fullsize_buffers[0] = 0;

    if (fullsize_buffers[1] && raw_info.buffer)
    {
        ASSERT(fullsize_buffers[1] == UNCACHEABLE(raw_info.buffer));
    }
    fullsize_buffers[1] = 0;
}

static REQUIRES(settings_sem)
void free_buffers()
{
    reset_buffer_slots();

    if (shoot_mem_suite)
    {
        shoot_free_suite(shoot_mem_suite);
        shoot_mem_suite = 0;
    }
    if (srm_mem_suite)
    {
        srm_free_suite(srm_mem_suite);
        srm_mem_suite = 0;
    }
}

static REQUIRES(settings_sem)
void mlv_rec_warm_buffers()
{
    if (!shoot_mem_suite && !srm_mem_suite)
        return;

    update_resolution_params();
    setup_buffers();
}

static REQUIRES(settings_sem)
void realloc_buffers()
{
    /* reallocate all memory from Canon */
    info_led_on();
    free_buffers();
    
    /* allocate the entire memory, but only use large chunks */
    /* yes, this may be a bit wasteful, but at least it works */
    /* note: full memory allocation is very slow (1-2 seconds) */
    shoot_mem_suite = shoot_malloc_suite(0);
    srm_mem_suite = use_srm_memory ? srm_malloc_suite(0) : 0;
    info_led_off();

    printf("Shoot memory: %s\n", shoot_mem_suite ? format_memory_size(shoot_mem_suite->size) : "N/A");
    printf("SRM memory: %s\n", srm_mem_suite ? format_memory_size(srm_mem_suite->size) : "N/A");

    mlv_rec_warm_buffers();
}

/* skip double buffering for Full-Res preset, this gain an extra slot, didn't notice side effects */
int Full_Res_LV()
{
    /* picture quality must be set to RAW for entry-level cams from Canon menu to gain an extra SRM memory chunk */
    /* https://www.magiclantern.fm/forum/index.php?topic=26521.msg239231#msg239231 */
    if (cam_eos_m)
    {
        if (raw_info.width > 5208 && raw_info.height > 3478)
        {
            printf("Skipping double-buffering for Full-Res LV\n");
            return 1;
        }
    }

    return 0;
}

/* internal memory management - allocate frame slots and fullsize raw buffers
 * from memory suites already allocated from Canon with realloc_buffers
 * this routine is fast and will get called every time we refresh the raw parameters */
static REQUIRES(settings_sem)
int setup_buffers()
{
    /* allocate memory for double buffering */
    /* (we need a single large contiguous chunk) */

    /* the EDMAC on old models might copy a little more,
     * depending on how the EDMAC size was interpreted back then
     * todo: double-check (for now, allocate a bit more, just in case)
     */
    int fullres_buf_size = raw_info.width * (raw_info.height + 2) * BPP/8;

    int pre_recording_settings = pre_record | (rec_trigger << 8);

    if (configured_max_frame_size == max_frame_size &&
        configured_fullres_buf_size == fullres_buf_size &&
        configured_pre_recording_settings == pre_recording_settings)
    {
        /* current configuration still valid, nothing to do */
        return 2;
    }

    if (!shoot_mem_suite && !srm_mem_suite)
    {
        printf("No memory suites.\n");
        return 0;
    }

    printf("Setting up buffers (frame size %s, ", format_memory_size(max_frame_size));
    printf("fullres size %s)\n", format_memory_size(fullres_buf_size));

    /* discard old full-size buffers */
    fullsize_buffers[0] = fullsize_buffers[1] = 0;

    if (fullres_buf_size > 20 * 1024 * 1024 - 1024 && !OUTPUT_COMPRESSION)
    {
        /* large buffers? assume single-buffering is safe for uncompressed output */
        printf("Using single buffering (check with Show EDMAC).\n");
        fullsize_buffers[0] = UNCACHEABLE(raw_info.buffer);
    }

    /* allocate a full-size buffer, if we haven't one already */
    if (!Full_Res_LV()) // skip double buffering for Full-Res LV, to gain extra slot
    {
        if (!fullsize_buffers[0])
        {
            printf("Trying double buffering (shoot, full size %s)...\n", format_memory_size(fullres_buf_size));
            fullsize_buffers[0] = alloc_fullsize_buffer(shoot_mem_suite, fullres_buf_size);
        }
        if (!fullsize_buffers[0])
        {
            printf("Trying double buffering (SRM)...\n");
            fullsize_buffers[0] = alloc_fullsize_buffer(srm_mem_suite, fullres_buf_size);
        }
    }

    if (!fullsize_buffers[0])
    {
        /* still unsuccessful? */
        printf("Back to single buffering (check with Show EDMAC).\n");
        fullsize_buffers[0] = UNCACHEABLE(raw_info.buffer);
    }

    /* reuse Canon's buffer */
    fullsize_buffers[1] = UNCACHEABLE(raw_info.buffer);

    /* anything wrong? */
    if(fullsize_buffers[0] == 0 || fullsize_buffers[1] == 0)
    {
        /* buffers will be freed by caller in the cleanup section */
        printf("Could not allocate full-size buffers.\n");
        return 0;
    }

    /* allocate frame slots from the two memory suites */
    total_slot_count = 0;
    valid_slot_count = 0;

    int chunk_index = 0;
    chunk_index = add_mem_suite(shoot_mem_suite, chunk_index, max_frame_size, fullres_buf_size);
    printf("%d slots from shoot_malloc.\n", valid_slot_count);
    chunk_index = add_mem_suite(srm_mem_suite, chunk_index, max_frame_size, fullres_buf_size);

    if (0)
    {
        /* keeping SRM allocated will block the half-shutter
         * and may show BUSY on the screen. */
        /* assuming no other task will allocate during recording, 
         * this intentional use-after-free should be fine */
        srm_free_suite(srm_mem_suite);
        srm_mem_suite = 0;
    }

    printf("Allocated %d slots.\n", valid_slot_count);

    /* we need at least 2 slots */
    if (valid_slot_count < 2)
    {
        return 0;
    }

    /* note: rec_trigger is implemented via pre_recording
     * even if pre_record is turned off, we still reuse its state machine
     * for the rec_trigger feature - with an empty pre-recording buffer
     */
    if (pre_record || rec_trigger)
    {
        /* how much should we pre-record? */
        int max_frames = pre_record_calc_max_frames(valid_slot_count);
        pre_record_num_frames = pre_record_calc_num_frames(valid_slot_count, max_frames);
        printf("Pre-rec: %d frames (max %d)\n", pre_record_num_frames, max_frames);
    }

    configured_max_frame_size = max_frame_size;
    configured_fullres_buf_size = fullres_buf_size;
    configured_pre_recording_settings = pre_recording_settings;
    return 1;
}

#define BUFFER_DISPLAY_X 30
#define BUFFER_DISPLAY_Y 50

static void show_buffer_status()
{
    if (!liveview_display_idle()) return;
    
    if (show_graph == 1)
    {
        int y = BUFFER_DISPLAY_Y + 50;
        uint32_t chunk_start = (uint32_t) slots[0].ptr;

        for (int i = 0; i < total_slot_count; i++)
        {
            if (i > 0 && slots[i].ptr != slots[i-1].ptr + slots[i-1].size)
            {
                /* new chunk */
                chunk_start = (uint32_t) slots[i].ptr;
                y += 10;
                if (y > 400) return;
            }

            int color = slots[i].status == SLOT_FREE      ? COLOR_GRAY(10) :
                        slots[i].is_meta                  ? COLOR_BLUE :
                        slots[i].status == SLOT_WRITING   ? COLOR_GREEN1 :
                        slots[i].status == SLOT_FULL      ? COLOR_LIGHT_BLUE :
                        slots[i].status == SLOT_RESERVED  ? COLOR_GRAY(50) :
                        slots[i].status == SLOT_LOCKED    ? COLOR_YELLOW :
                                                            COLOR_RED ;

            uint32_t x1 = (uint32_t) slots[i].ptr - chunk_start;
            uint32_t x2 = x1 + slots[i].size;
            x1 = 650 * (x1/1024) / (32*1024) + BUFFER_DISPLAY_X;
            x2 = 650 * (x2/1024) / (32*1024) + BUFFER_DISPLAY_X;
            x1 = COERCE(x1, 0, 720);
            x2 = COERCE(x2, 0, 720);

            for (uint32_t x = x1; x < x2; x++)
            {
                draw_line(x, y, x, y+7, color);
            }
            draw_line(x1, y, x1, y+7, COLOR_BLACK);
            draw_line(x2, y, x2, y+7, COLOR_BLACK);
        }
    }
    else
    {
        int free = count_free_slots();
        int x = frame_count % 720;
        int ymin = 120;
        int ymax = 400;
        int y = ymin + free * (ymax - ymin) / valid_slot_count;
        fill_circle(x, y, 3, COLOR_BLACK);
        static int prev_x = 0;
        static int prev_y = 0;
        if (prev_x && prev_y && prev_x < x)
        {
            draw_line(prev_x, prev_y, x, y, COLOR_BLACK);
        }
        prev_x = x;
        prev_y = y;
        bmp_draw_rect(COLOR_BLACK, 0, ymin, 720, ymax-ymin);

        /* absolute estimation of number of frames, with current write speed */
        int xp = predict_frames(
            measured_write_speed * 1024 / 100 * 1024,
            valid_slot_count
        ) % 720;
        draw_line(xp, ymax, xp, ymin, COLOR_RED);

        /* relative estimation, from now on*/
        int xr = predict_frames(
            measured_write_speed * 1024 / 100 * 1024,
            free
        ) % 720;

        draw_line(x, y, x+xr, ymin, COLOR_YELLOW);
    }
}

static REQUIRES(LiveViewTask)
void panning_update()
{
    if (!FRAMING_PANNING) return;

    int sx = raw_info.active_area.x1 + (max_res_x - res_x) / 2;
    int sy = raw_info.active_area.y1 + (max_res_y - res_y) / 2;

    frame_offset_x = COERCE(
        frame_offset_x + frame_offset_delta_x, 
        raw_info.active_area.x1 - sx,
        raw_info.active_area.x1 + max_res_x - res_x - sx
    );
    
    frame_offset_y = COERCE(
        frame_offset_y + frame_offset_delta_y, 
        raw_info.active_area.y1 - sy,
        raw_info.active_area.y1 + max_res_y - res_y - sy
    );

    update_cropping_offsets();
}

static REQUIRES(ShootTask) EXCLUDES(settings_sem)
void raw_video_enable()
{
    take_semaphore(settings_sem, 0);

    /* toggle the lv_save_raw flag from raw.c */
    raw_lv_request();
    
    msleep(50);

    give_semaphore(settings_sem);
}

static REQUIRES(ShootTask) EXCLUDES(settings_sem)
void raw_video_disable()
{
    take_semaphore(settings_sem, 0);
    restore_bit_depth();
    raw_lv_release();
    give_semaphore(settings_sem);
}

static REQUIRES(ShootTask)
void raw_lv_request_update()
{
    static int raw_lv_requested = 0;

    if (raw_video_enabled && lv && is_movie_mode())
    {
        if (!raw_lv_requested)
        {
            raw_video_enable();
            raw_lv_requested = 1;
        }
    }
    else if (RAW_IS_IDLE)
    {
        if (raw_lv_requested)
        {
            raw_video_disable();
            raw_lv_requested = 0;
        }
    }
}

/* returns color */
static int update_status(char * buffer, int buffer_size)
{
    /* Calculate the stats */
    int fps = fps_get_current_x1000();  /* FPS x1000 */
    if (fps == 0)
        return UI_PILL;

    int p = pre_recorded_frames();      /* pre-recorded frames */
    int r = (frame_count - 1 - p);      /* recorded frames */
    int t = (r * 1000) / fps;           /* recorded time - truncated */

    /* estimate how many number of frames we can record from now on */
    /* (recent write speed if we have one, else the average of the whole clip;
     *  5% safety margin, as before) */
    int speed_for_pill = pill_write_speed ? pill_write_speed : measured_write_speed;
    int predicted_frames_left = predict_frames_pill(
        speed_for_pill * 1024 / 105 * 1024,
        count_free_slots()
    );

    /* estimate time left (only meaningful below 10000 frames, see below) */
    int time_left = (predicted_frames_left > 10000) ? 9999 : predicted_frames_left * 1000 / fps;

    /* string length */
    int len = 0;

    if (!buffer_full) 
    {
        /* time display while recording */
        len = snprintf(buffer, buffer_size, "%02d:%02d", t/60, t%60);

        /* special display for pre-recording */
        if (raw_recording_state == RAW_PRE_RECORDING)
        {
            /* display as recorded + pre-recorded (optionally with frames) */
            /* sequence at 7.4 fps: 0.0, 0.1 ... 0.7, 1.0, 1.1 ... 1.6, 2.0, 2.1 ... 2.7, 3.0 ... */
            /* (full seconds considered at 0, 8, 15, 23, 30, 37, 45, 52, 60, 67, 74...) */
            int P = (p * 1000) / fps;
            int R = (r * 1000) / fps;
            int rm = R / 60;
            int rs = R % 60;
            int rf = r - ((rs + rm * 60) * fps + 999) / 1000;
            int ps = P % 60;
            int pf = p - (ps * fps + 999) / 1000;

            /* show decimals? */
            /* recorded time: only for very short times (otherwise it's visual clutter) */
            /* pre-recorded: only when buffer is limited by available memory */
            int rd = rf && R < 5;
            int pd = pf && pre_recording_buffer_full();

            /* build the string */
            len = 0;
            if (1)  len += snprintf(buffer + len, buffer_size - len, "%02d:%02d", rm, rs);
            if (rd) len += snprintf(buffer + len, buffer_size - len, ".%df", rf);
            if (1)  len += snprintf(buffer + len, buffer_size - len, " + %02d", ps);
            if (pd) len += snprintf(buffer + len, buffer_size - len, ".%df", pf);

            /* pre-recording: sky blue box */
            return COLOR_PEN_SKY;
        }
        else if (predicted_frames_left > 10000)
        {
            /* assume continuous recording: dark grey box, no alarm */
            return UI_PILL;
        }
        else if (RAW_IS_RECORDING)
        {
            if (time_left < 100)
            {
                len += snprintf(buffer + len, buffer_size - len, " ~ %02d", time_left);
            }

            /* warning - recording not continuous.
             * dark grey, then amber (under 30 s), then bright red (under 10 s). */
            return (time_left < 10) ? COLOR_RED :
                   (time_left < 30) ? 19 /* amber (palette 19) */ :
                                      UI_PILL;
        }
        else
        {
            /* preparing, finishing */
            return UI_PILL;
        }
    } 
    else 
    {
        /* recording stopped - show number of frames */ 
        len = snprintf(buffer, buffer_size, "%d frames", frame_count - 1);
        return COLOR_RED;   /* recording stopped because the buffer filled: keep it an alarm */
    }
}

/* Display recording status in top info bar */
static LVINFO_UPDATE_FUNC(recording_status)
{
    static int aux = 0;
    static int prev_color = 0;
    if (!should_run_polling_action(800, &aux))
    {
        /* don't update much more often than 1 second */
        item->color_bg = prev_color;
        if (prev_color == 19) item->color_fg = COLOR_BLACK;   /* dark text on amber */
        return;
    }

    LVINFO_BUFFER(24);
    
    if ((indicator_display != INDICATOR_IN_LVINFO) || RAW_IS_IDLE) return;
    if (!measured_write_speed) return;

    prev_color = item->color_bg = update_status(buffer, sizeof(buffer));
    /* refined look: no grey box behind the time while all is well; the amber / red / blue
     * warning boxes stay */
    if (item->color_bg == UI_PILL) item->color_bg = COLOR_BLACK;
    if (prev_color == 19) item->color_fg = COLOR_BLACK;   /* dark text on amber */
}

/* Red border round the whole screen while recording (Settings: REC Border).  Repainted every
 * 250 ms (other drawing may cover it); when recording stops, what belongs under it is put back.
 * (REC_BORDER_W is defined above film_bars_missing) */
static void rec_border_rects(int r[4][4])
{
    int hdmi = ext_monitor_hdmi;
    int x0 = hdmi ? BMP_W_MINUS : 0, y0 = hdmi ? BMP_H_MINUS : 0;
    int x1 = hdmi ? BMP_W_PLUS : 720, y1 = hdmi ? BMP_H_PLUS : 480;
    int t = REC_BORDER_W;
    int rr[4][4] = {
        { x0, y0, x1 - x0, t },             /* top */
        { x0, y1 - t, x1 - x0, t },         /* bottom */
        { x0, y0 + t, t, y1 - y0 - 2 * t }, /* left */
        { x1 - t, y0 + t, t, y1 - y0 - 2 * t }, /* right */
    };
    memcpy(r, rr, sizeof(rr));
}

static int rec_border_drawn = 0;

/* called by lvinfo after it repaints the top / bottom bar, which cover the border's edges */
static void rec_border_repaint(void)
{
    if (!rec_border_drawn || !rec_border || !RAW_IS_RECORDING || !lv || gui_menu_shown())
        return;
    int r[4][4];
    rec_border_rects(r);
    for (int i = 0; i < 4; i++)
        bmp_fill(COLOR_RED, r[i][0], r[i][1], r[i][2], r[i][3]);
}

static void rec_border_step(void)
{
    static int last = 0;
    int want = rec_border && RAW_IS_RECORDING && lv && !gui_menu_shown() && display_is_on();
    int r[4][4];
    rec_border_rects(r);
    if (want)
    {
        if (!rec_border_drawn || should_run_polling_action(250, &last))
        {
            BMP_LOCK(
                for (int i = 0; i < 4; i++)
                    bmp_fill(COLOR_RED, r[i][0], r[i][1], r[i][2], r[i][3]);
            )
            rec_border_drawn = 1;
        }
    }
    else if (rec_border_drawn)
    {
        rec_border_drawn = 0;
        if (lv && !gui_menu_shown())
        {
            BMP_LOCK(
                for (int i = 0; i < 4; i++)
                    status_area_restore(r[i][0], r[i][1], r[i][2], r[i][3]);
            )
        }
    }
}

/* Display the 'Recording...' icon and status */
static REQUIRES(ShootTask)
void show_recording_status()
{
    static int auxrec = INT_MIN;
    int redraw_interval = (show_graph == 2) ? 50 : 1000;
    if (!should_run_polling_action(redraw_interval, &auxrec))
    {
        /* don't update very often */
        return;
    }

    /* update average write speed */
    int speed[MAX_WRITER_THREADS] = {0};
    int idle_percent[MAX_WRITER_THREADS] = {0};
    int num_threads = (card_spanning) ? MAX_WRITER_THREADS : 1;
    if (RAW_IS_RECORDING && !buffer_full)
    {
        measured_write_speed = 0;
        for (int thread = 0; thread < num_threads; ++thread)
        {
            if (writing_time[thread])
            { /* TODO: include SD speed */
                speed[thread] += written_total[thread] * 100 / 1024 / writing_time[thread]; // KiB and msec -> MiB/s x100
                idle_percent[thread] = idle_time[thread] * 100 / (writing_time[thread] + idle_time[thread]);
                measured_write_speed_thread[thread] = speed[thread];
                measured_write_speed += measured_write_speed_thread[thread];
                speed[thread] /= 10;
            }
        }

        /* recent write speed for the pill: speed over the time since the last check,
         * averaged over about four checks.  Needs at least half a second of actual
         * writing, so short intervals are skipped.  Measures thread 0 (single card). */
        {
            static int64_t last_total = 0;
            static int last_wtime = 0;
            if (written_total[0] < last_total || writing_time[0] < last_wtime)
            {
                /* new clip */
                last_total = 0;
                last_wtime = 0;
            }
            int dt = writing_time[0] - last_wtime;
            if (dt >= 500)
            {
                int now = (int)((written_total[0] - last_total) / 1024) * 100 / dt;
                pill_write_speed = pill_write_speed ? (pill_write_speed * 3 + now) / 4 : now;
                last_total = written_total[0];
                last_wtime = writing_time[0];
            }
        }
    }

    /* Determine if we should redraw */
    if (RAW_IS_RECORDING && liveview_display_idle())
    {
        switch (indicator_display)
        {
            case INDICATOR_IN_LVINFO:
                /* If displaying in the info bar, force a refresh */
                lens_display_set_dirty();
                break;

            case INDICATOR_RAW_BUFFER:
                show_buffer_status();
                /* fall-through */
                break;

            case INDICATOR_ON_SCREEN:
            {
                /* Position the Recording Icon */
                int rl_x = 500;
                int rl_y = 40;
                int rl_icon_width=0;

                /* Use the same status as the LVInfo indicator */
                char status[16];
                int rl_color = update_status(status, sizeof(status));
                int len = strlen(status);
                snprintf(status + len, sizeof(status) - len, "               ");

                /* No box behind the text (it showed the picture through the black bars):
                 * put back what belongs under the status first (picture inside the frame,
                 * black bars and frame line outside), then draw outlined text on top. */
                int rl_h = 5 + font_med.height + font_small.height * num_threads + 4;
                BMP_LOCK( status_area_restore(rl_x, rl_y, 720 - 4 - rl_x, rl_h); )

                /* Draw the movie camera icon */
                rl_icon_width = bfnt_draw_char(
                    ICON_ML_MOVIE,
                    rl_x, rl_y,
                    rl_color, NO_BG_ERASE
                );

                /* Display the Status */
                bmp_printf(
                    SHADOW_FONT(FONT(FONT_MED, COLOR_WHITE, COLOR_BLACK)),
                    rl_x+rl_icon_width+5, rl_y+5,
                    status
                );

                /* Additional info over the LVInfo indicator */
                /* (recording speed etc), write a separate line for each card */
                for (int thread = 0; thread < num_threads; ++thread)
                {
                    if (writing_time[thread])
                    {
                        char msg[64];
                        snprintf(msg, sizeof(msg), "%d.%01dMB/s", speed[thread]/10, speed[thread]%10);
                        if (idle_time[thread])
                        {
                            if (idle_percent[thread]) { STR_APPEND(msg, ", %d%% idle", idle_percent[thread]); }
                            else { STR_APPEND(msg,", %dms idle", idle_time[thread]); }
                        }
                        bmp_printf (SHADOW_FONT(FONT(FONT_SMALL, COLOR_WHITE, COLOR_BLACK)), rl_x+rl_icon_width+5, rl_y+5+font_med.height+font_small.height*thread, "%s  ", msg);
                    }
                }
            }
        }
    }
}

static void lvrecov_log_state(void);
static void stop_ev_flush(void);

static REQUIRES(ShootTask) EXCLUDES(settings_sem)
unsigned int raw_rec_polling_cbr(unsigned int unused)
{
    if (!compress_mq) return 0;

    static int lvrecov_aux = INT_MIN;
    if (should_run_polling_action(100, &lvrecov_aux))
    {
        lvrecov_log_state();
        stop_ev_flush();
    }

    raw_lv_request_update();

    /* auto-disable raw video in photo mode or outside LiveView */
    int raw_video_active = raw_video_enabled && lv && is_movie_mode();

    /* when Canon state changes, their memory layout may change too
     * reallocate the memory when this happens */
    static int prev_state = -1;
    static int realloc = 0;
    int current_state =
        (raw_video_active   ? 1 : 0) |      /* force realloc when re-enabling */
        (RECORDING_H264     ? 2 : 0) ;      /* this one can be tricky */
      //(lv_dispsize == 1   ? 4 : 0) ;      /* needed? */

    /* changing video mode or picture quality
     * may also require reallocation
     * squeeze everything here (a bit hackish) */
    current_state ^= (pic_quality << 4);
    current_state ^= (video_mode_resolution << 8);
    current_state ^= (video_mode_fps << 16);
    current_state ^= (video_mode_crop << 24);

    if (current_state != prev_state)
    {
        realloc = 1;
    }
    prev_state = current_state;
    
    /* free our buffers when raw.c request a new buffer then reallocate when raw.c is done 
       free our buffers when raw.c goes back to DEFAULT_RAW_BUFFER and reallocate freed memory */
    if (allocating_new_buffer_is_needed || mlv_lite_reallocate_please)
    {
        gui_uilock(UILOCK_EVERYTHING);
        take_semaphore(settings_sem, 0);
        free_buffers();
        realloc = 1;
        if (mlv_lite_reallocate_please == 1)
        {
            mlv_lite_reallocate_please = 0;
        }
        give_semaphore(settings_sem);
        gui_uilock(UILOCK_NONE);
    }

    /* caveat: we may get out of LiveView before recording fully stops
     * don't free the resources if the raw video task is still active */
    if (!raw_video_active && RAW_IS_IDLE)
    {
        /* raw video turned off? free any resources we might have got */
        if (shoot_mem_suite || srm_mem_suite)
        {
            gui_uilock(UILOCK_EVERYTHING);
            take_semaphore(settings_sem, 0);
            free_buffers();
            give_semaphore(settings_sem);
            gui_uilock(UILOCK_NONE);
        }
        return 0;
    }

    /* reallocate buffers if needed (only if not recording) */
    /* reallocate buffers only after raw.c finish allocating its buffer */
    if (realloc && RAW_IS_IDLE && gui_state == GUISTATE_IDLE
        && !allocating_new_buffer_is_needed && !mlv_lite_reallocate_please)
    {
        gui_uilock(UILOCK_EVERYTHING);
        take_semaphore(settings_sem, 0);
        realloc_buffers();
        realloc = 0;
        give_semaphore(settings_sem);
        gui_uilock(UILOCK_NONE);
    }

#ifdef CONFIG_EOSM
    if (eosm_slot_rewarm_pending && RAW_IS_IDLE && !gui_menu_shown())
    {
        take_semaphore(settings_sem, 0);
        mlv_rec_warm_buffers();
        eosm_slot_rewarm_pending = 0;
        give_semaphore(settings_sem);
    }
#endif

    /* update settings when changing video modes (outside menu) */
    if (RAW_IS_IDLE && !gui_menu_shown())
    {
        refresh_raw_settings(0);
        refresh_cropmarks_if_changed();
    }
    film_frame_settle_redraw();
    kill_gd_bars_restore();
    overlay_bars_restore();
    rec_border_step();
    
    /* update status messages */
    show_recording_status();

    return 0;
}

static void unhack_liveview_vsync(int unused);

static REQUIRES(LiveViewTask)
void FAST hack_liveview_vsync()
{
    
    if (!PREVIEW_HACKED) return;
    
    if (RAW_IS_RECORDING && frame_count == 0)
    {
        for (int channel = 0; channel < 32; channel++)
        {
            /* silence out the EDMACs used for HD and LV buffers */
            int pitch = edmac_get_length(channel) & 0xFFFF;
            if (pitch == vram_lv.pitch || pitch == vram_hd.pitch)
            {
                uint32_t reg = edmac_get_base(channel);
                //printf("Hack %d %x %dx%d\n", channel, reg, shamem_read(reg + 0x10) & 0xFFFF, shamem_read(reg + 0x10) >> 16);
                *(volatile uint32_t *)(reg + 0x10) = shamem_read(reg + 0x10) & 0xFFFF;
            }
        }
    }

    /* note: we are pausing and resuming LiveView at the end anyway
     * so undoing this hack is no longer needed */
}

static void (*lvfaceEnd)() = 0;
static void (*aewbSuspend)() = 0;
static void (*CartridgeCancel)() = 0;

static int more_hacks_are_supported = 0;
static int CartridgeCancel_works = 0;

int is_more_hacks_selected()
{
    if (small_hacks >= 2) return 1;

    return 0;
}

void mlv_lite_set_small_hacks_more(void)
{
    if (small_hacks < 2)
        small_hacks = 2;
}

static int WillSuspendAeWbTask = 0; // flag tells that we are going to suspend AeWb task

/* V10 STOP-C: on a normal EOS M stop, skip the Live View pause / resume (its x1 step showed
 * artifacts on the LCD and dropped the HDMI signal).  Only when this recording did not stop
 * Canon's own tasks: Speed Boost Max suspends the AE/WB task and face detection, and only a
 * Live View pause / resume brings those back, so those stops keep the pause / resume. */
#ifndef FG_STOP_NO_PAUSE
#define FG_STOP_NO_PAUSE 1
#endif
static int canon_tasks_stopped = 0;     /* hack_liveview stopped AE/WB or face detection this take */

int AeWbTask_Disabled()
{
    if (WillSuspendAeWbTask) return 1;
    return 0;
}

int mlv_raw_rec_busy()
{
    return !RAW_IS_IDLE;
}

/* Kill Global Draw: the Film Format frame is made of ML-drawn black bars and an edge line.
 * With Global Draw killed nothing redraws them, so they are drawn here once at the start of
 * the recording, and put back by kill_gd_bars_restore() if something wipes them. */
static void draw_film_bars(void)
{
    int fx, fy, fw, fh;
    if (kill_gd_frame_rect(&fx, &fy, &fw, &fh))
    {
        /* on HDMI the bitmap has a margin left of / above x=0,y=0 (BMP_W_MINUS, BMP_H_MINUS) that is
         * visible on the monitor: the bars must cover it too, or the picture shows through there */
        int x1 = COERCE(fx, BMP_W_MINUS, BMP_W_PLUS);
        int y1 = COERCE(fy, BMP_H_MINUS, BMP_H_PLUS);
        int x2 = COERCE(fx + fw, BMP_W_MINUS, BMP_W_PLUS);
        int y2 = COERCE(fy + fh, BMP_H_MINUS, BMP_H_PLUS);
        bmp_fill(COLOR_BLACK, BMP_W_MINUS, BMP_H_MINUS, BMP_W_PLUS - BMP_W_MINUS, y1 - BMP_H_MINUS);   /* top    */
        bmp_fill(COLOR_BLACK, BMP_W_MINUS, y2, BMP_W_PLUS - BMP_W_MINUS, BMP_H_PLUS - y2);             /* bottom */
        bmp_fill(COLOR_BLACK, BMP_W_MINUS, y1, x1 - BMP_W_MINUS, y2 - y1);                             /* left   */
        bmp_fill(COLOR_BLACK, x2, y1, BMP_W_PLUS - x2, y2 - y1);                                       /* right  */
        /* edge: FILM_LINE_W px white line just outside the frame, the same as the normal frame line */
        bmp_draw_rect(COLOR_WHITE, x1 - 1, y1 - 1, x2 - x1 + 2, y2 - y1 + 2);
        if (FILM_LINE_W >= 2)
            bmp_draw_rect(COLOR_WHITE, x1 - 2, y1 - 2, x2 - x1 + 4, y2 - y1 + 4);
        /* the bars cover the REC border: put it straight back (no gap until its next 250 ms repaint) */
        rec_border_repaint();
    }
}

/* While recording with Kill Global Draw on: twice a second, look at one pixel inside a bar and,
 * only if the bars are gone, draw them again.  Costs one pixel read when nothing is wrong. */
static void kill_gd_bars_restore(void)
{
    static int last = 0;
    if (!kill_gd || !RAW_IS_RECORDING)
        return;
    int now = get_ms_clock();
    if (now - last < 500)
        return;
    last = now;
    if (film_bars_missing(1))
        draw_film_bars();
}

/* V10: the same while recording with overlays ON.  Changing the aperture with Up/Down while
 * recording made Canon wipe the overlay layer: the frame's bars were gone and what lies beyond
 * the picture showed through (in 2/3" on HDMI: a blue field and striped junk on the right), and
 * nothing put them back until the recording stopped.  Twice a second, look at the middle of the
 * side bars (only those: the top and bottom bars carry the info text and meters, which are not
 * black); if one is gone, do a full redraw (bars, guide, info bars), then wait 2 s. */
static int film_side_bars_missing(void)
{
    int x, y, w, h;
    if (!film_frame_rect(&x, &y, &w, &h))
        return 0;
    /* the whole bitmap's width: over HDMI it has a margin beyond the crop-mark area, visible on
     * the monitor (V10 test: in 2/3" 16:9 the junk was out there, where one probe in the middle of
     * the bar did not see it); three probes a side, clear of the REC border */
    int xa = ext_monitor_hdmi ? BMP_W_MINUS : 0, xp = ext_monitor_hdmi ? BMP_W_PLUS : 720;
    xp = MIN(xp, BMP_W_PLUS) - 1;
    if (rec_border_drawn) { xa += REC_BORDER_W; xp -= REC_BORDER_W; }
    for (int k = 1; k <= 3; k++)
    {
        if (x - xa >= 8 &&
            bmp_getpixel(xa + (x - xa) * k / 4, y + h / 2) != COLOR_BLACK) return 1;               /* left  */
        if (xp - (x + w) >= 8 &&
            bmp_getpixel(x + w + (xp - (x + w)) * k / 4, y + h / 2) != COLOR_BLACK) return 1;      /* right */
    }
    return 0;
}

/* black down both sides of the frame, out to the bitmap's edges (HDMI margin too), level with the
 * frame (the info bars above and below are left alone), then the REC border back on top */
static void film_side_bars_fill(void)
{
    int x, y, w, h;
    if (!film_frame_rect(&x, &y, &w, &h))
        return;
    int xa = ext_monitor_hdmi ? BMP_W_MINUS : 0, xp = ext_monitor_hdmi ? BMP_W_PLUS : 720;
    /* 4 px clear of the frame: its white line stays (V10 test: S16 lost the line's right edge) */
    int fx1 = COERCE(x - 4, xa, xp), fx2 = COERCE(x + w + 4, xa, xp);
    if (fx1 > xa) bmp_fill(COLOR_BLACK, xa, y, fx1 - xa, h);
    if (xp > fx2) bmp_fill(COLOR_BLACK, fx2, y, xp - fx2, h);
    /* HDMI: the margin outside the overlay area, full height (nothing of ours is drawn there but
     * the REC border; the junk also showed level with the info bars) */
    if (ext_monitor_hdmi)
    {
        int ya = BMP_H_MINUS, yp = BMP_H_PLUS;
        if (os.x0 > xa)     bmp_fill(COLOR_BLACK, xa, ya, os.x0 - xa, yp - ya);
        if (xp > os.x_max)  bmp_fill(COLOR_BLACK, os.x_max, ya, xp - os.x_max, yp - ya);
        if (os.y0 > ya)     bmp_fill(COLOR_BLACK, xa, ya, xp - xa, os.y0 - ya);
        if (yp > os.y_max)  bmp_fill(COLOR_BLACK, xa, os.y_max, xp - xa, yp - os.y_max);
    }
    rec_border_repaint();
}

static void overlay_bars_restore(void)
{
    static int next = 0, fill_at = 0;
    if (kill_gd || !RAW_IS_RECORDING || !get_global_draw() || gui_menu_shown())
    {
        fill_at = 0;
        return;
    }
    int now = get_ms_clock();
    /* after the redraw has run: also the margins the redraw does not paint */
    if (fill_at && now >= fill_at)
    {
        fill_at = 0;
        BMP_LOCK( film_side_bars_fill(); )
    }
    if (now < next)
        return;
    /* V10 test: every 100 ms (was 500: the junk showed for most of a second).  Canon redraws its
     * screen on a button press even when we take the key, so this repair is what limits the flash.
     * Six pixel reads per check. */
    next = now + 100;
    if (film_side_bars_missing())
    {
        redraw();
        fill_at = now + 300;
        next = now + 1000;
    }
}

static REQUIRES(RawRecTask)
void hack_liveview(int unhack)
{
    /* Kill Global Draw: stop all ML drawing during recording (saves CPU and
     * memory bandwidth). In Film Format modes the frame is made of ML-drawn
     * bars, which would vanish with the rest of the overlays; so, after
     * clearing the screen, draw the bars once (static, no further redraws). */
    static int gd_was_killed = 0;
    if (kill_gd)
    {
        if (!unhack)
        {
            idle_globaldraw_dis();
            clrscr();
            gd_was_killed = 1;

            draw_film_bars();
        }
        else if (gd_was_killed)
        {
            idle_globaldraw_en();
            gd_was_killed = 0;
        }
    }
    
    if (small_hacks)
    {
        /* disable canon graphics (gains a little speed) */
        static int canon_gui_was_enabled;
        if (!unhack)
        {
            canon_gui_was_enabled = !canon_gui_front_buffer_disabled();
            canon_gui_disable_front_buffer();
        }
        else if (canon_gui_was_enabled)
        {
            canon_gui_enable_front_buffer(0);
            canon_gui_was_enabled = 0;
        }

        /* disable auto exposure and auto white balance */
    //Allows for af while using hacks
    if (is_manual_focus())
    {
        call("aewb_enableaewb", unhack ? 1 : 0);  /* for new cameras */
    }
        call("lv_ae",           unhack ? 1 : 0);  /* for old cameras */
        call("lv_wb",           unhack ? 1 : 0);

        
        /* change dialog refresh timer from 50ms to 8192ms */
        uint32_t dialog_refresh_timer_addr = /* in StartDialogRefreshTimer */
            cam_eos_m ? 0xFF539C1C :
            /* ... */
            0;
        uint32_t dialog_refresh_timer_orig_instr = 0xe3a00032; /* mov r0, #50 */
        uint32_t dialog_refresh_timer_new_instr  = 0xe3a00a02; /* change to mov r0, #8192 */

        if (dialog_refresh_timer_addr)
        {
            if (!unhack) /* hack */
            {
                int err = patch_instruction(
                    dialog_refresh_timer_addr, dialog_refresh_timer_orig_instr, dialog_refresh_timer_new_instr, 
                    "raw_rec: slow down Canon dialog refresh timer"
                );
                
                if (err)
                {
                    NotifyBox(1000, "Hack error at %x:\nexpected %x, got %x", dialog_refresh_timer_addr, dialog_refresh_timer_orig_instr, *(volatile uint32_t*)dialog_refresh_timer_addr);
                    beep_custom(1000, 2000, 1);
                }
            }
            else /* unhack */
            {
                unpatch_memory(dialog_refresh_timer_addr);
            }
        }
    }
    
    /*  https://www.magiclantern.fm/forum/index.php?topic=26443.0 */
    /*  The hacks would be disabled/reset after calling PauseLiveView after stopping RAW video recording */
        
    if (more_hacks_are_supported) // Not all of models support these hacks (like 550D/5D2); the functions are not presented in Canon firmware
    {
        if (!video_mode_crop && !use_h264_proxy()) /*  Exlude Movie Crop Mode and H.264 Proxy from these hacks  */
        {
            if (!unhack) /* hack */
            {
                WillSuspendAeWbTask = 1; // we are going to suspend AeWb task (check code around shutter_blanking_idle in crop_rec.c)
#ifndef CONFIG_EOSM
                wait_lv_frames(1);
#endif

                if (small_hacks == 2)
                {
                    canon_tasks_stopped = 1;
                    lvfaceEnd();
                    if (more_hacks == 1)
                    {
                        aewbSuspend();
                    }
                    else
                    {
                        //Exclude certatin custom settings in crop rec.
                        if (Arrows_U_D != 3 && Arrows_L_R != 3 && SET_button != 2 && SET_button != 3 && is_manual_focus())
                        {
                            aewbSuspend();
                        }
                    }
                    //if ((Arrows_U_D != 1 && is_manual_focus()) || (bit_depth_analog == 3 && crop_preset_1x3_res != 3))
                    //{
                      //  aewbSuspend();
                    //}
                }

                if (small_hacks == 3 && CartridgeCancel_works) // CartridgeCancel_works: calling CartridgeCancel(); freezes LiveView in some models
                {
                    canon_tasks_stopped = 1;
                    lvfaceEnd();
                    aewbSuspend();
                    CartridgeCancel();
                    wait_lv_frames(2); /* In some cases the first frame would be corrupted when calling CartridgeCancel */
                }
            }
        }
    }
}

static REQUIRES(LiveViewTask) FAST
int choose_next_capture_slot()
{
    /* keep on rolling? */
    /* O(1) */
    if (
        capture_slot >= 0 && 
        capture_slot + 1 < total_slot_count && 
        slots[capture_slot + 1].ptr == slots[capture_slot].ptr + slots[capture_slot].size && 
        slots[capture_slot + 1].status == SLOT_FREE &&
        !force_new_buffer
       )
        return capture_slot + 1;

    /* choose a new buffer? */
    /* choose the largest contiguous free section */
    /* O(n), n = total_slot_count */
    int len = 0;
    void* prev_ptr = PTR_INVALID;
    int prev_size = 0;
    int best_len = 0;
    int best_index = -1;
    for (int i = 0; i < total_slot_count; i++)
    {
        if (slots[i].status == SLOT_FREE)
        {
            if (slots[i].ptr == prev_ptr + prev_size)
            {
                len++;
                prev_ptr = slots[i].ptr;
                prev_size = slots[i].size;
                if (len > best_len)
                {
                    best_len = len;
                    best_index = i - len + 1;
                }
            }
            else
            {
                len = 1;
                prev_ptr = slots[i].ptr;
                prev_size = slots[i].size;
                if (len > best_len)
                {
                    best_len = len;
                    best_index = i;
                }
            }
        }
        else
        {
            len = 0;
            prev_ptr = PTR_INVALID;
        }
    }

    /* fixme: */
    /* avoid 32MB writes, they are slower (they require two DMA calls) */
    /* go back a few K and the speed is restored */
    //~ best_len = MIN(best_len, (32*1024*1024 - 8192) / max_frame_size);
    
    force_new_buffer = 0;

    return best_index;
}

static NO_THREAD_SAFETY_ANALYSIS    /* fixme */
void shrink_slot(int slot_index, int new_frame_size)
{
    uint32_t old_int = cli();

    int i = slot_index;

    /* round to 512 multiples for file write speed - see frame_size_padded */
    int new_size = (VIDF_HDR_SIZE + new_frame_size + 4 + 511) & ~511;
    int old_size = slots[i].size;
    int dif_size = old_size - new_size;
    ASSERT(dif_size >= 0);

    //printf("Shrink slot %d from %d to %d.\n", i, old_size, new_size);
    
    if (dif_size ==  0)
    {
        /* nothing to do */
        sei(old_int);
        return;
    }

    slots[i].size = new_size;
    slots[i].payload_size = new_frame_size;
    ((mlv_vidf_hdr_t*)slots[i].ptr)->blockSize
        = slots[i].size;

    int linked =
        (i+1 < total_slot_count) &&
        (slots[i+1].status == SLOT_FREE || slots[i+1].status == SLOT_RESERVED) &&
        (slots[i+1].ptr == slots[i].ptr + old_size);

    if (linked)
    {
        /* adjust the next slot from the same chunk (increase its size) */
        slots[i+1].ptr  -= dif_size;
        slots[i+1].size += dif_size;
        
        /* if it's big enough, mark it as available */
        if (slots[i+1].size >= max_frame_size)
        {
            if (slots[i+1].status == SLOT_RESERVED)
            {
                //printf("Slot %d becomes available (%d >= %d).\n", i, slots[i+1].size, max_frame_size);
                slots[i+1].status = SLOT_FREE;
                valid_slot_count++;
            }
            else
            {
                /* existing free slots will get shifted, without changing their size */
                ASSERT(slots[i+1].size - dif_size == max_frame_size);
                ASSERT(slots[i+1].status == SLOT_FREE);
            }
            shrink_slot(i+1, max_frame_size - VIDF_HDR_SIZE - 4);
            ASSERT(slots[i+1].size == max_frame_size);
        }
    }

    sei(old_int);
}

static NO_THREAD_SAFETY_ANALYSIS    /* fixme */
void free_slot(int slot_index)
{
    /* this is called from both vsync and raw_rec_task */
    uint32_t old_int = cli();

    int i = slot_index;

    slots[i].write_size = 0;
    slots[i].status = SLOT_RESERVED;
    valid_slot_count--;

    if (slots[i].size == max_frame_size)
    {
        slots[i].status = SLOT_FREE;
        valid_slot_count++;
        sei(old_int);
        return;
    }

    ASSERT(slots[i].size < max_frame_size);

    /* reallocate all reserved slots from this chunk to full frames */
    /* the remaining reserved slots will be moved at the end */

    /* find first slot from this chunk */
    while ((i-1 >= 0) &&
           (slots[i-1].status == SLOT_FREE || slots[i-1].status == SLOT_RESERVED) &&
           (slots[i].ptr == slots[i-1].ptr + slots[i-1].size))
    {
        i--;
    }
    int start = i;

    /* find last slot from this chunk */
    i = slot_index;
    while ((i+1 < total_slot_count) &&
           (slots[i+1].status == SLOT_FREE || slots[i+1].status == SLOT_RESERVED) &&
           (slots[i+1].ptr == slots[i].ptr + slots[i].size))
    {
        i++;
    }
    int end = i;

    //printf("Reallocating slots %d...%d.\n", start, end);
    void * start_ptr = slots[start].ptr;
    void * end_ptr = slots[end].ptr + slots[end].size;
    void * ptr = start_ptr;
    for (i = start; i <= end; i++)
    {
        slots[i].ptr = ptr;
        
        if (slots[i].status == SLOT_FREE)
        {
            valid_slot_count--;
        }

        if (ptr + max_frame_size <= end_ptr)
        {
            slots[i].status = SLOT_FREE;
            slots[i].size = max_frame_size;
            valid_slot_count++;
        }
        else
        {
            /* first reserved slot will have non-zero size */
            /* all others 0 */
            slots[i].status = SLOT_RESERVED;
            slots[i].size = end_ptr - ptr;
            ASSERT(slots[i].size < max_frame_size);
        }
        ptr += slots[i].size;
    }

    sei(old_int);
}

static REQUIRES(LiveViewTask)
void FAST pre_record_discard_frame()
{
    /* discard old frames */
    /* also adjust frame_count so all frames start from 1,
     * just like the rest of the code assumes */

    for (int i = 0; i < total_slot_count; i++)
    {
        /* at the moment of this call, there should be no slots in progress */
        ASSERT(slots[i].status != SLOT_CAPTURING);

        /* first frame is "pre_record_first_frame" */
        if (slots[i].status == SLOT_FULL)
        {
            if (slots[i].frame_number == pre_record_first_frame)
            {
                free_slot(i);
                frame_count--;
            }
            else if (slots[i].frame_number > pre_record_first_frame)
            {
                slots[i].frame_number--;
                ((mlv_vidf_hdr_t*)slots[i].ptr)->frameNumber
                    = slots[i].frame_number - 1;
            }
        }
    }
}

static REQUIRES(LiveViewTask)
void FAST pre_record_queue_frames()
{
    /* queue all captured frames for writing */
    /* (they are numbered from 1 to frame_count-1; frame 0 is skipped) */
    /* they are not ordered, which complicates things a bit */
    printf("Pre-rec: queueing frames %d to %d.\n", pre_record_first_frame, frame_count-1);

    int i = 0;
    for (int current_frame = pre_record_first_frame; current_frame < frame_count; current_frame++)
    {
        /* consecutive frames tend to be grouped, 
         * so this loop will not run every time */
        while (slots[i].status != SLOT_FULL || slots[i].frame_number != current_frame)
        {
            INC_MOD(i, total_slot_count);
        }
        
        writing_queue[writing_queue_tail] = i;
        INC_MOD(writing_queue_tail, COUNT(writing_queue));
        INC_MOD(i, total_slot_count);
    }
}

static REQUIRES(LiveViewTask)
void pre_record_discard_frame_if_no_free_slots()
{
    for (int i = 0; i < total_slot_count; i++)
    {
        if (slots[i].status == SLOT_FREE)
        {
            return;
        }
    }

    pre_record_discard_frame();
}

static REQUIRES(LiveViewTask)
void FAST pre_record_vsync_step()
{
    if (raw_recording_state == RAW_RECORDING)
    {
        if (!pre_record_triggered)
        {
            /* return to pre-recording state */
            pre_record_first_frame = frame_count;
            raw_recording_state = RAW_PRE_RECORDING;
            printf("Pre-rec: back to pre-recording (frame %d).\n", pre_record_first_frame);
            /* fall through the next block */
        }
    }

    if (raw_recording_state == RAW_PRE_RECORDING)
    {
        ASSERT(pre_record_num_frames);

        if (!pre_record_first_frame)
        {
            /* start pre-recording (first attempt) */
            pre_record_first_frame = frame_count;
            printf("Pre-rec: starting from frame %d.\n", pre_record_first_frame);
        }

        if (pre_record_triggered)
        {
            /* make sure we have a free slot, no matter what */
            pre_record_discard_frame_if_no_free_slots();

            pre_record_queue_frames();
    
            if (rec_trigger != REC_TRIGGER_HALFSHUTTER_PRE_ONLY)
            {
                /* done, from now on we can just record normally */
                raw_recording_state = RAW_RECORDING;
            }
            else
            {
                /* do not resume recording; just start a new pre-recording "session" */
                /* trick to allow reusing all frames for pre-recording */
                pre_record_triggered = 0;
                pre_record_first_frame = frame_count;
            }
        }
        else if (pre_recording_buffer_full())
        {
            pre_record_discard_frame();
        }
    }
}

#define FRAME_SENTINEL 0xA5A5A5A5 /* for double-checking EDMAC operations */

static REQUIRES(LiveViewTask)
void frame_add_checks(int slot_index)
{
    ASSERT(slots[slot_index].ptr);
    void* ptr = slots[slot_index].ptr + VIDF_HDR_SIZE;
    uint32_t edmac_size = (slots[slot_index].payload_size + 3) & ~3;
    uint32_t* frame_end = ptr + edmac_size - 4;
    uint32_t* after_frame = ptr + edmac_size;
    uint32_t* last_valid = slots[slot_index].ptr + slots[slot_index].size - 4;
    ASSERT(after_frame <= last_valid);
    *(volatile uint32_t*) frame_end = FRAME_SENTINEL; /* this will be overwritten by EDMAC */
    *(volatile uint32_t*) after_frame = FRAME_SENTINEL; /* this shalt not be overwritten */
}

static void frame_fake_edmac_check(int slot_index)
{
    ASSERT(slots[slot_index].ptr);
    void* ptr = slots[slot_index].ptr + VIDF_HDR_SIZE;
    uint32_t edmac_size = (slots[slot_index].payload_size + 3) & ~3;
    uint32_t* after_frame = ptr + edmac_size;
    *(volatile uint32_t*) after_frame = FRAME_SENTINEL;
}

static REQUIRES(RawRecTask)
int frame_check_saved(int slot_index)
{
    ASSERT(slots[slot_index].ptr);
    void* ptr = slots[slot_index].ptr + VIDF_HDR_SIZE;
    uint32_t edmac_size = (slots[slot_index].payload_size + 3) & ~3;
    uint32_t* frame_end = ptr + edmac_size - 4;
    uint32_t* after_frame = ptr + edmac_size;
    if (*(volatile uint32_t*) after_frame != FRAME_SENTINEL)
    {
        /* EDMAC overflow */
        return -1;
    }
    
    if (*(volatile uint32_t*) frame_end == FRAME_SENTINEL)
    {
        /* frame not yet complete */
        return 0;
    }
    
    /* looks alright */
    return 1;
}

/* log EDMAC state every X microseconds */
static const int LOG_INTERVAL = 500;

static uint32_t edmac_start_clock = 0;

/* from edmac-memcpy.c */
extern uint32_t edmac_read_chan;
extern uint32_t raw_write_chan;

static uint32_t edmac_read_base;
static uint32_t edmac_wraw_base;
static uint32_t edmac_frame_duration;

static volatile uint32_t edmac_spy_active = 0;

static void FAST edmac_spy_poll(int last_expiry, void* unused)
{
    if (!edmac_spy_active)
    {
        /* finished */
        return;
    }

    /* schedule next call */
    SetHPTimerNextTick(last_expiry, LOG_INTERVAL, edmac_spy_poll, edmac_spy_poll, 0);

    /* this routine requires LCLK enabled */
    if (!(MEM(0xC0400008) & 0x2))
    {
        return;
    }

    /* both pointers are operating on raw buffer */
    /* make sure read is always in advance of write */
    uint32_t rd = MEM(edmac_read_base + 8);
    uint32_t wr = MEM(edmac_wraw_base + 8);

    /* only check when the channels are operating on raw buffer */
    uint32_t buf = (uint32_t) CACHEABLE(raw_info.buffer);
    uint32_t end = (uint32_t) CACHEABLE(raw_info.buffer) + raw_info.frame_size;
    if (rd < buf || rd > end) return;
    if (wr < buf || wr > end) return;

    /* plot the read and write pointers */
    uint32_t clock = GET_DIGIC_TIMER();
    uint32_t r_active = MEM(edmac_read_base);
    uint32_t w_active = MEM(edmac_wraw_base);
    int x  = 50 + (clock - edmac_start_clock) * 512 / edmac_frame_duration;
    if (x < 0 || x > 700) return;
    int yr = 360 - ((rd - buf) / 128) * 200 / (raw_info.frame_size / 128);
    int yw = 360 - ((wr - buf) / 128) * 200 / (raw_info.frame_size / 128);
    bmp_putpixel(x, yr, r_active ? COLOR_GREEN1 : COLOR_GRAY(50));
    bmp_putpixel(x, yw, w_active ? COLOR_RED : COLOR_BLACK);
}

static void edmac_start_spy()
{
    /* double-check whether we can use single-buffering */
    /* read from raw buffer is done on edmac_read_chan (edmac-memcpy) or 8 (5D3 lossless) */
    /* write to raw buffer is always done on raw_write_chan (EDMAC_RAW_SLURP) */
    edmac_read_base = edmac_get_base(OUTPUT_COMPRESSION ? 8 : edmac_read_chan);
    edmac_wraw_base = edmac_get_base(raw_write_chan);
    int fps = fps_get_current_x1000();
    if (fps == 0)
        return;

    edmac_frame_duration = 1e9 / fps;
    if (show_edmac && !edmac_spy_active && !RAW_IS_IDLE)
    {
        edmac_spy_active = 1;
        SetHPTimerAfterNow(LOG_INTERVAL, edmac_spy_poll, edmac_spy_poll, 0);
    }
}

static void edmac_stop_spy()
{
    edmac_spy_active = 0;
}

/* V10: minutes of recording the card holds at the current settings, for the top bar in standby
 * (in place of the free GB).  Returns minutes + 1, and 0 when it cannot be worked out (raw video
 * off, no size or rate yet): 0 is also what the core gets when this module is not loaded.
 * Picture data only: sound adds about 0.2 MB/s, under 1 % of any format. */
int mlv_lite_card_minutes_left(void)
{
    if (!raw_video_enabled || !is_movie_mode())
        return 0;
    int fps = fps_get_current_x1000();
    int frame = frame_size_uncompressed;        /* read without the lock: one int, a display estimate */
    if (fps <= 0 || frame <= 0)
        return 0;
    if (OUTPUT_COMPRESSION)
    {
        int ratio = pill_compression_ratio ? pill_compression_ratio : get_estimated_compression_ratio();
        frame = frame / 100 * ratio;
    }
    else
    {
        frame = max_frame_size ? max_frame_size : frame;
    }
    int64_t bytes_per_s = (int64_t) (frame + 64) * fps / 1000;      /* + the frame's block header */
    if (bytes_per_s <= 0)
        return 0;
    int64_t free_bytes = (int64_t) get_free_space_32k(get_shooting_card()) * 32768;
    int64_t minutes = free_bytes / bytes_per_s / 60;
    return (minutes > 9999 ? 9999 : (int) minutes) + 1;
}

/* Record only from a fully refreshed LiveView/RAW/EDMAC state. */
static REQUIRES(RawRecTask)
int raw_rec_start_ready(void)
{
    int fps = fps_get_current_x1000();
    int raw_ready = raw_params_ready_for_rec();
    int geometry_ready = res_x > 0 && res_y > 0 && raw_info.buffer;
    int buffers_ready = max_frame_size > VIDF_HDR_SIZE
        && frame_size_uncompressed > 0 && valid_slot_count >= 2;
    int edmac_ready = edmac_get_base(raw_write_chan) != 0xffffffff
        && edmac_get_base(OUTPUT_COMPRESSION ? 8 : edmac_read_chan) != 0xffffffff;

    if (fps > 0 && raw_ready && geometry_ready && buffers_ready && edmac_ready)
        return 1;

    trace_write(raw_rec_trace_ctx,
        "[start-check] fps=%d raw=%d geom=%d buf=%d edmac=%d res=%dx%d slots=%d frame=%d rawbuf=%x",
        fps, raw_ready, geometry_ready, buffers_ready, edmac_ready,
        res_x, res_y, valid_slot_count, max_frame_size, (uint32_t) raw_info.buffer);
    return 0;
}

/* Event-only diagnostics for unstable LiveView transitions. */
#define LVRECOV_LOG_FILE "ML/LOGS/LVRECOV.LOG"
#define LVRECOV_OLD_FILE "ML/LOGS/LVRECOV.OLD"
/* crop_rec_lv_transition_diag: declared in crop_rec.h (weak: returns 0 when crop_rec is not loaded).
 * The MODULE_FUNCTION pointer used here before never got connected: the log lines had no details. */

/* V10 record-stop diagnostics: each step of the stop sequence, kept in memory while it runs (no
 * card access then) and appended to LVRECOV.LOG by the polling task once the recorder is idle. */
#define STOP_EV_MAX 48
static struct { int ms; int lv; int zoom; int value; const char * what; } stop_ev[STOP_EV_MAX];
static volatile int stop_ev_count = 0;
static volatile int stop_ev_lost = 0;

void mlv_lite_stop_event(const char * what, int value)
{
    uint32_t old = cli();
    int i = stop_ev_count;
    if (i < STOP_EV_MAX)
    {
        stop_ev[i].ms = get_ms_clock();
        stop_ev[i].lv = lv;
        stop_ev[i].zoom = lv_dispsize;
        stop_ev[i].value = value;
        stop_ev[i].what = what;
        stop_ev_count = i + 1;
    }
    else
        stop_ev_lost++;
    sei(old);
}

static void stop_ev_flush(void)
{
    if (!stop_ev_count || !RAW_IS_IDLE)
        return;
    FILE *f = FIO_CreateFileOrAppend(LVRECOV_LOG_FILE);
    if (!f)
        return;
    char line[128];
    int n = stop_ev_count;
    for (int i = 0; i < n; i++)
    {
        int len = snprintf(line, sizeof(line), "%08d EVENT +%d ms %s (%d) lv=%d zoom=x%d\n",
            stop_ev[i].ms, stop_ev[i].ms - stop_ev[0].ms, stop_ev[i].what, stop_ev[i].value,
            stop_ev[i].lv, stop_ev[i].zoom);
        FIO_WriteFile(f, line, len);
    }
    if (stop_ev_lost)
    {
        int len = snprintf(line, sizeof(line), "EVENT %d more not kept\n", stop_ev_lost);
        FIO_WriteFile(f, line, len);
    }
    FIO_CloseFile(f);
    uint32_t old = cli();
    /* events noted while writing (the check is still running) stay for the next flush */
    for (int i = n; i < stop_ev_count; i++)
        stop_ev[i - n] = stop_ev[i];
    stop_ev_count -= n;
    stop_ev_lost = 0;
    sei(old);
}

static void lvrecov_log_state(void)
{
    static int last_lv = -1;
    static int last_invalid = -1;
    static int last_fps = -1;
    static int last_zoom = -1;
    static int last_crop = -1;
    static int last_ar = -1;
    static int last_res_x = -1;
    static int last_res_y = -1;
    static int last_raw_x = -1;
    static int last_raw_y = -1;
    static int last_guard_signature = INT_MIN;

    /* Never touch the card from this diagnostic path while a clip is active. */
    if (RAW_IS_RECORDING || RAW_IS_PREPARING)
        return;

    int fps = fps_get_current_x1000();
    int zoom = lv_dispsize;
    int crop = get_config_var("crop.preset");
    int ar = get_config_var("crop.preset_aspect_ratio");
    int raw_ready = raw_params_ready_for_rec();
    int geometry_ready = raw_info.width > 0 && raw_info.height > 0 && raw_info.buffer;
    int buffers_ready = max_frame_size > VIDF_HDR_SIZE
        && frame_size_uncompressed > 0 && valid_slot_count >= 2;
    uint32_t edmac_read = edmac_get_base(OUTPUT_COMPRESSION ? 8 : edmac_read_chan);
    uint32_t edmac_write = edmac_get_base(raw_write_chan);
    int edmac_ready = edmac_read != 0xffffffff && edmac_write != 0xffffffff;
    int invalid = lv && (fps <= 0 || !raw_ready || !geometry_ready || !buffers_ready || !edmac_ready);
    char guard[320] = "";
    int guard_signature = crop_rec_lv_transition_diag(guard, sizeof(guard));

    if (lv == last_lv && invalid == last_invalid && fps == last_fps && zoom == last_zoom
        && crop == last_crop && ar == last_ar && res_x == last_res_x && res_y == last_res_y
        && raw_info.width == last_raw_x && raw_info.height == last_raw_y
        && guard_signature == last_guard_signature)
        return;

    last_lv = lv;
    last_invalid = invalid;
    last_fps = fps;
    last_zoom = zoom;
    last_crop = crop;
    last_ar = ar;
    last_res_x = res_x;
    last_res_y = res_y;
    last_raw_x = raw_info.width;
    last_raw_y = raw_info.height;
    last_guard_signature = guard_signature;

    char line[704];
    int len = snprintf(line, sizeof(line),
        "%08d %s lv=%d fps=%d zoom=x%d crop=%d ar=%d out=%dx%d raw=%dx%d buf=%08x slots=%d frame=%d ready=%d/%d/%d/%d edmac=%08x/%08x %s\n",
        get_ms_clock(), invalid ? "INVALID" : "STATE",
        lv, fps, zoom, crop, ar, res_x, res_y, raw_info.width, raw_info.height,
        (uint32_t)raw_info.buffer, valid_slot_count, max_frame_size,
        raw_ready, geometry_ready, buffers_ready, edmac_ready, edmac_read, edmac_write, guard);

    unsigned size = 0;
    FIO_GetFileSize(LVRECOV_LOG_FILE, &size);
    if (size > 64 * 1024)
    {
        /* keep the previous part as LVRECOV.OLD: plain truncation once lost the start-up the log
         * was meant to show (yellow 1:1 after power-on, V9 test) */
        FIO_RemoveFile(LVRECOV_OLD_FILE);
        FIO_RenameFile(LVRECOV_LOG_FILE, LVRECOV_OLD_FILE);
    }

    FILE *f = FIO_CreateFileOrAppend(LVRECOV_LOG_FILE);
    if (!f)
        return;

    /* mark each power-on, so one start-up can be told from the next */
    static int session_marked = 0;
    if (!session_marked)
    {
        session_marked = 1;
        const char * mark = "-------- power on --------\n";
        FIO_WriteFile(f, mark, strlen(mark));
    }

    FIO_WriteFile(f, line, len);
    FIO_CloseFile(f);
}


static void edmac_cbr_r(void *ctx)
{
}

static void edmac_cbr_w(void *ctx)
{
    edmac_active = 0;
    edmac_copy_rectangle_adv_cleanup();
}

static void compress_task()
{
    ASSERT(compress_mq == 0);
    compress_mq = msg_queue_create("compress_mq", 10);
    ASSERT(compress_mq);

    /* fixme: setting size 0x41a100, 0x41a200 or nearby value results in lockup, why?! */
    /* fixme: will overflow if the input data is not a valid image */

    /* run forever */
    while (1)
    {
        uint32_t msg;
        msg_queue_receive(compress_mq, (struct event**)&msg, 0);

        if (msg == (uint32_t) INT_MAX)
        {
            /* start recording */

            if (OUTPUT_COMPRESSION == 0)
            {
                /* get exclusive access to our edmac channels */
                edmac_memcpy_res_lock();
                printf("EDMAC copy resources locked.\n");
            }

            edmac_start_spy();

            continue;
        }

        if (msg == (uint32_t) INT_MIN)
        {
            /* stop_recording */

            if (OUTPUT_COMPRESSION == 0)
            {
                /* exclusive edmac access no longer needed */
                edmac_memcpy_res_unlock();
                printf("EDMAC copy resources unlocked.\n");
            }

            edmac_stop_spy();

            continue;
        }

        int slot_index = msg & 0xFFFF;
        int fullsize_index = msg >> 16;

        /* we must receive a slot marked as "capturing in progress" */
        ASSERT(slots[slot_index].status == SLOT_CAPTURING);
        ASSERT(slots[slot_index].ptr);

        void* out_ptr = slots[slot_index].ptr + VIDF_HDR_SIZE;
        void* fullSizeBuffer = fullsize_buffers[fullsize_index];

        edmac_start_clock = GET_DIGIC_TIMER();

        if (OUTPUT_COMPRESSION)
        {
            /* PackMem appears to require stricter memory alignment */
            ASSERT(((uint32_t)out_ptr & 0x3F) == 0);
            ASSERT((max_frame_size & 0xFFF) == 0);
            struct memSuite * outSuite = CreateMemorySuite(out_ptr, max_frame_size, 0);
            ASSERT(outSuite);

            int compressed_size = lossless_compress_raw_rectangle(
                outSuite, fullSizeBuffer,
                raw_info.width, (skip_x + 7) & ~7, skip_y & ~1,
                res_x, res_y
            );

            /* only report compression errors while recording
             * some of them appear during video mode switches
             * unlikely to cause actual trouble - silence them for now */
            if (compressed_size < 0 && !RAW_IS_IDLE)
            {
                printf("Compression error %d at frame %d\n", compressed_size, frame_count-1);
                ASSERT(0);
            }

            DeleteMemorySuite(outSuite);

            if (1)
            {
                if (compressed_size >= frame_size_uncompressed)
                {
                    printf("\nCompressed size higher than uncompressed - corrupted frame?\n");
                    printf("Please reboot, then decrease vertical resolution in crop_rec menu.\n\n");
                    buffer_full = 1;
                    ASSERT(0);
                }
                else if (compressed_size > max_frame_size - VIDF_HDR_SIZE - 4)
                {
                    printf("Compressed size too high - too much detail or noise?\n");
                    printf("Consider using uncompressed 10/12-bit.");
                    buffer_full = 1;
                    ASSERT(0);
                }

                /* resize frame slots on the fly, to compressed size */
                if (!RAW_IS_IDLE)
                {
                    shrink_slot(slot_index, MIN(compressed_size, max_frame_size - VIDF_HDR_SIZE - 4));
                }
                
                /* our old EDMAC check assumes frame sizes known in advance - not the case here */
                frame_fake_edmac_check(slot_index);
            }

            if (compressed_size > 0)
            {
                measured_compression_ratio = (compressed_size/128) * 100 / (frame_size_uncompressed/128);

                /* smoothed copy for the pill: about 1 s at 24 fps */
                pill_compression_ratio = pill_compression_ratio
                    ? (pill_compression_ratio * 23 + measured_compression_ratio) / 24
                    : measured_compression_ratio;
            }
        }
        else
        {
            edmac_active = 1;
            edmac_copy_rectangle_cbr_start(
                (void*)out_ptr, fullSizeBuffer,
                raw_info.pitch,
                (skip_x+7)/8*BPP, skip_y/2*2,
                res_x*BPP/8, 0, 0, res_x*BPP/8, res_y,
                &edmac_cbr_r, &edmac_cbr_w, NULL
            );
        }
        
        /* mark it as completed */
        slots[slot_index].status = SLOT_FULL;
    }
}

static REQUIRES(LiveViewTask) FAST
void process_frame(int next_fullsize_buffer_pos)
{
    /* skip the first frame(s) */
    if (frame_count <= 0)
    {
        frame_count++;
        return;
    }

    /* some modules may do some specific stuff right when we started recording */
    if (frame_count == 1)
    {
        mlv_rec_call_cbr(MLV_REC_EVENT_STARTED, NULL);
    }

    /* other modules can ask for some frames to skip, e.g. for syncing audio */
    if (skip_frames > 0)
    {
        skip_frames--;
        return;
    }
    
    if (edmac_active)
    {
        /* EDMAC too slow */
        NotifyBox(2000, "EDMAC timeout.");
        buffer_full = 1;
        return;
    }
    
    pre_record_vsync_step();
    
    /* where to save the next frame? */
    capture_slot = choose_next_capture_slot(capture_slot);

    if (capture_slot < 0 && raw_recording_state == RAW_PRE_RECORDING)
    {
        /* pre-recording? we can just discard frames as needed */
        do
        {
            pre_record_discard_frame();
            capture_slot = choose_next_capture_slot();
            skipped_frames++;
        }
        while (capture_slot < 0);
        bmp_printf(FONT_MED, 50, 50, "Skipped %d frames", skipped_frames);
    }

    if (capture_slot >= 0)
    {
        /* okay */
        slots[capture_slot].frame_number = frame_count;
        slots[capture_slot].status = SLOT_CAPTURING;
        frame_add_checks(capture_slot);

        if (raw_recording_state == RAW_PRE_RECORDING)
        {
            /* pre-recording before trigger? don't queue frames for writing */
            /* (do nothing here) */
        }
        else
        {
            /* send it for saving, even if it isn't done yet */
            /* (the recording thread will wait until it's done) */
            writing_queue[writing_queue_tail] = capture_slot;
            INC_MOD(writing_queue_tail, COUNT(writing_queue));
        }
    }
    else
    {
        /* card too slow */
        buffer_full = 1;
        return;
    }

    /* set VIDF metadata for this frame */
    vidf_hdr.frameNumber = slots[capture_slot].frame_number - 1;
    mlv_set_timestamp((mlv_hdr_t*)&vidf_hdr, mlv_start_timestamp);
    vidf_hdr.cropPosX = (skip_x + 7) & ~7;
    vidf_hdr.cropPosY = skip_y & ~1;
    vidf_hdr.panPosX = skip_x;
    vidf_hdr.panPosY = skip_y;
    *(mlv_vidf_hdr_t*)(slots[capture_slot].ptr) = vidf_hdr;

    //~ printf("saving frame %d: slot %d ptr %x\n", frame_count, capture_slot, ptr);

    /* copy current frame to our buffer and crop it to its final size */
    /* for some reason, compression cannot be started from vsync */
    /* let's delegate it to another task */
    ASSERT(compress_mq);
    msg_queue_post(compress_mq, capture_slot | (next_fullsize_buffer_pos << 16));

    /* advance to next frame */
    frame_count++;

    return;
}

static REQUIRES(LiveViewTask)
unsigned int FAST raw_rec_vsync_cbr(unsigned int unused)
{
    if (!raw_video_enabled) return 0;
    if (!compress_mq) return 0;
    if (!is_movie_mode()) return 0;

    hack_liveview_vsync();
 
    /* panning window is updated when recording, but also when not recording */
    panning_update();

    if (!RAW_IS_RECORDING) return 0;
    if (!raw_lv_settings_still_valid()) { raw_recording_state = RAW_FINISHING; return 0; }
    if (buffer_full) return 0;
    
    /* double-buffering */
    raw_lv_redirect_edmac(fullsize_buffers[fullsize_buffer_pos % 2]);

    /* advance to next buffer for the upcoming capture */
    int next_fullsize_buffer_pos = (fullsize_buffer_pos + 1) % 2;

    process_frame(next_fullsize_buffer_pos);

    fullsize_buffer_pos = next_fullsize_buffer_pos;

    return 0;
}

static REQUIRES(LiveViewTask)
unsigned int FAST raw_rec_vsync_setparam_cbr(unsigned int unused)
{
    if (use_h264_proxy() && (RAW_IS_PREPARING || RAW_IS_FINISHING))
    {
        /* blacken the H.264 frames that won't end up in the RAW clip */
        /* H.264 might contain a few more frames; important? */
        /* note: the new setting applies to next LiveView frame
         * so the first RAW frame would also end up black;
         * to skip it, we initialize frame_count with -1 */
        set_frame_shutter_timer(0);
        return CBR_RET_STOP;
    }

    return CBR_RET_CONTINUE;
}

static const char* get_cf_dcim_dir()
{
    static char dcim_dir[FIO_MAX_PATH_LENGTH];
    struct card_info * card = get_shooting_card();
    if (is_dir("A:/")) card = get_card(CARD_A);
    snprintf(dcim_dir, sizeof(dcim_dir), "%s:/DCIM/%03d%s", card->drive_letter, card->folder_number, get_dcim_dir_suffix());
    return dcim_dir;
}

/* Highest reel / clip already on the card for camera letter 'cam' (files named like A001C001.MLV
 * in the movie folder).  Returns 0 when there is none: a new card, so a new reel. */
static int three_digits(const char * p)
{
    for (int i = 0; i < 3; i++)
        if (p[i] < '0' || p[i] > '9') return -1;
    return (p[0] - '0') * 100 + (p[1] - '0') * 10 + (p[2] - '0');
}

static int reel_clip_scan(char cam, int * reel_out, int * clip_out)
{
    char dir[FIO_MAX_PATH_LENGTH];
    snprintf(dir, sizeof(dir), "%s/", get_cf_dcim_dir());
    struct fio_file file;
    struct fio_dirent * d = FIO_FindFirstEx(dir, &file);
    int best_reel = 0, best_clip = 0;
    if (!IS_ERROR(d))
    {
        do
        {
            const char * n = file.name;
            if (file.mode & ATTR_DIRECTORY) continue;
            if (strlen(n) != 12 || n[0] != cam || n[4] != 'C' || strcmp(n + 8, ".MLV")) continue;
            int r = three_digits(n + 1), c = three_digits(n + 5);
            if (r <= 0 || c < 0) continue;
            if (r > best_reel || (r == best_reel && c > best_clip)) { best_reel = r; best_clip = c; }
        }
        while (FIO_FindNextEx(d, &file) == 0);
        FIO_FindClose(d);
    }
    *reel_out = best_reel;
    *clip_out = best_clip;
    return best_reel > 0;
}

static char* get_next_raw_movie_file_name()
{
    static char filename[100];

    if (clip_names >= 1 && clip_names <= 8 && !use_h264_proxy())
    {
        char cam = 'A' + clip_names - 1;
        int reel, clip;
        if (!reel_clip_scan(cam, &reel, &clip))
        {
            reel = (reel_last >= 1 && reel_last < 999) ? reel_last + 1 : 1;    /* new card: next reel */
            clip = 0;
        }
        /* no %c here: Canon's snprintf does not handle it (the first test build named the clip
         * "AAAA...A", 82 letters, no extension, and every clip overwrote it) */
        char cam_str[2] = { cam, 0 };
        int ok = 0;
        for (int tries = 0; tries < 100; tries++)
        {
            if (++clip > 999) { reel = reel % 999 + 1; clip = 1; }
            snprintf(filename, sizeof(filename), "%s/%s%03dC%03d.MLV", get_cf_dcim_dir(), cam_str, reel, clip);
            uint32_t size;
            if (FIO_GetFileSize(filename, &size) != 0 || size == 0) { ok = 1; break; }
        }
        /* safety: the name must end in "X999C999.MLV"; otherwise fall back to the date name */
        int len = strlen(filename);
        if (ok && len >= 12 && filename[len - 12] == cam && filename[len - 8] == 'C' &&
            !strcmp(filename + len - 4, ".MLV") && (len == 12 || filename[len - 13] == '/'))
        {
            reel_last = reel;
            return filename;
        }
    }

    struct tm now;
    LoadCalendarFromRTC(&now);

    for (int number = 0 ; number < 100; number++)
    {
        if (use_h264_proxy())
        {
            /**
             * Try to match Canon movie file names
             * Use the file number from the H.264 card; increment if there are duplicates
             */
            snprintf(filename, sizeof(filename), "%s/%s%04d.MLV", get_cf_dcim_dir(), get_file_prefix(), MOD(get_shooting_card()->file_number + number, 10000));
        }
        else
        {
            /**
             * Get unique file names from the current date/time
             * last field gets incremented if there's another video with the same name
             */
            snprintf(filename, sizeof(filename), "%s/M%02d-%02d%02d.MLV", get_cf_dcim_dir(), now.tm_mday, now.tm_hour, COERCE(now.tm_min + number, 0, 99));
        }
        
        /* already existing file? */
        uint32_t size;
        if( FIO_GetFileSize( filename, &size ) != 0 ) break;
        if (size == 0) break;
    }
    
    return filename;
}

/* Returns output to filename_out, which should have length MAX_PATH */
static void get_next_chunk_file_name(char* base_name, int chunk, char * filename_out, int thread)
{
    /* change file extension, according to chunk number: RAW, R00, R01 and so on */
    snprintf(filename_out, MAX_PATH, "%s", base_name);
    int len = strlen(filename_out);
    snprintf(filename_out + len - 2, 3, "%02d", chunk-1);

    /* Set drive letters for card spanning */
    if (card_spanning)
    {
        switch (thread)
        {
           case 0:
                filename_out[0] = 'A';
                break;
            case 1:
                filename_out[0] = 'B';
                break;
        }
    }
}

/* this tells the audio backend that we are going to record sound */
static ml_cbr_action h264_proxy_snd_rec_cbr (const char *event, void *data)
{
    uint32_t *status = (uint32_t*)data;
    
    if (use_h264_proxy() && sound_recording_enabled_canon())
    {
        *status = 1;
        return ML_CBR_STOP;
    }
    
    return ML_CBR_CONTINUE;
}

static REQUIRES(RawRecTask)
void init_mlv_chunk_headers(struct raw_info * raw_info)
{
    mlv_start_timestamp = mlv_set_timestamp(NULL, 0);
    
    uint64_t file_guid = mlv_generate_guid();

    for (int thread = 0; thread < MAX_WRITER_THREADS; ++thread)
    {
        memset(&file_hdr[thread], 0, sizeof(mlv_file_hdr_t));
        mlv_init_fileheader(&file_hdr[thread]);
        file_hdr[thread].fileGuid = file_guid;
        file_hdr[thread].fileNum = 0;
        file_hdr[thread].fileCount = 0; //autodetect
        file_hdr[thread].fileFlags = 4;
        file_hdr[thread].videoClass = MLV_VIDEO_CLASS_RAW |
            (OUTPUT_COMPRESSION ? MLV_VIDEO_CLASS_FLAG_LJ92 : 0);
        file_hdr[thread].audioClass = 0;
        file_hdr[thread].videoFrameCount = 0; //autodetect
        file_hdr[thread].audioFrameCount = 0;
        int fps = fps_get_current_x1000();
        file_hdr[thread].sourceFpsNom = fps ? fps : 1;
        file_hdr[thread].sourceFpsDenom = 1000;
        if (fps >= 23973 && fps <= 23979)
        {
            /* 23.976: label it exactly as 24000/1001 instead of 23.973..23.979
             * (the read-back above is truncated to 1/1000 fps) */
            file_hdr[thread].sourceFpsNom = 24000;
            file_hdr[thread].sourceFpsDenom = 1001;
        }
    }
    
    memset(&rawi_hdr, 0, sizeof(mlv_rawi_hdr_t));
    mlv_set_type((mlv_hdr_t *)&rawi_hdr, "RAWI");
    mlv_set_timestamp((mlv_hdr_t *)&rawi_hdr, mlv_start_timestamp);
    rawi_hdr.blockSize = sizeof(mlv_rawi_hdr_t);
    rawi_hdr.xRes = res_x;
    rawi_hdr.yRes = res_y;
    rawi_hdr.raw_info = *raw_info;

    memset(&rawc_hdr, 0, sizeof(mlv_rawc_hdr_t));
    mlv_set_type((mlv_hdr_t *)&rawc_hdr, "RAWC");
    mlv_set_timestamp((mlv_hdr_t *)&rawc_hdr, mlv_start_timestamp);
    rawc_hdr.blockSize = sizeof(mlv_rawc_hdr_t);

    /* copy all fields from raw_capture_info */
    rawc_hdr.sensor_res_x = raw_capture_info.sensor_res_x;
    rawc_hdr.sensor_res_y = raw_capture_info.sensor_res_y;
    rawc_hdr.sensor_crop  = raw_capture_info.sensor_crop;
    rawc_hdr.reserved     = raw_capture_info.reserved;
    rawc_hdr.binning_x    = raw_capture_info.binning_x;
    rawc_hdr.skipping_x   = raw_capture_info.skipping_x;
    rawc_hdr.binning_y    = raw_capture_info.binning_y;
    rawc_hdr.skipping_y   = raw_capture_info.skipping_y;
    rawc_hdr.offset_x     = raw_capture_info.offset_x;
    rawc_hdr.offset_y     = raw_capture_info.offset_y;

    /* overwrite bpp relevant information */
    rawi_hdr.raw_info.bits_per_pixel = BPP;
    rawi_hdr.raw_info.pitch = rawi_hdr.raw_info.width * BPP / 8;

    /* scale black and white levels, minimizing the roundoff error */
    int black14 = rawi_hdr.raw_info.black_level;
    int white14 = rawi_hdr.raw_info.white_level;
    int bpp_scaling = (1 << (14 - BPP));
    rawi_hdr.raw_info.black_level = (black14 + bpp_scaling/2) / bpp_scaling;
    rawi_hdr.raw_info.white_level = (white14 + bpp_scaling/2) / bpp_scaling;
    
    if (cam_eos_m)
    {
        /* Analog-gain bit depths: fixed whites (same clip points as LV zebras/hist).
         * 14-bit: keep calibrated/autodetected white from raw_info (do not force 16200). */
        /* V10: measured clip levels, per ISO (raw.c, raw_analog_white_level); were 2870 / 3692 / 5336 */
        if (OUTPUT_10BIT) rawi_hdr.raw_info.white_level = raw_analog_white_level(10);
        if (OUTPUT_11BIT) rawi_hdr.raw_info.white_level = raw_analog_white_level(11);
        if (OUTPUT_12BIT) rawi_hdr.raw_info.white_level = raw_analog_white_level(12);
    }

    mlv_fill_idnt(&idnt_hdr, mlv_start_timestamp);
    mlv_fill_expo(&expo_hdr, mlv_start_timestamp);
    mlv_fill_lens(&lens_hdr, mlv_start_timestamp);
    mlv_fill_rtci(&rtci_hdr, mlv_start_timestamp);
    mlv_fill_wbal(&wbal_hdr, mlv_start_timestamp);

    /* init MLV header for each frame (VIDF) */
    memset(&vidf_hdr, 0, sizeof(mlv_vidf_hdr_t));
    mlv_set_type((mlv_hdr_t*)&vidf_hdr, "VIDF");
    vidf_hdr.blockSize  = max_frame_size;
    vidf_hdr.frameSpace = VIDF_HDR_SIZE - sizeof(mlv_vidf_hdr_t);
}

static REQUIRES(RawRecTask)
int write_mlv_chunk_headers(FILE* f, int chunk, int thread)
{
    /* looks a bit cleaner not to have several return points */
    int fail = 0;
    
    /* all chunks contain the MLVI header */
    fail |= !mlv_write_hdr(f, (mlv_hdr_t *)&file_hdr[thread]);
    
    /* only the first chunk contains this information if nothing changes */
    if(chunk == 0)
    {
        fail |= !mlv_write_hdr(f, (mlv_hdr_t *)&rawi_hdr);
        fail |= !mlv_write_hdr(f, (mlv_hdr_t *)&rawc_hdr);
        fail |= !mlv_write_hdr(f, (mlv_hdr_t *)&idnt_hdr);
        fail |= !mlv_write_hdr(f, (mlv_hdr_t *)&expo_hdr);
        fail |= !mlv_write_hdr(f, (mlv_hdr_t *)&lens_hdr);
        fail |= !mlv_write_hdr(f, (mlv_hdr_t *)&rtci_hdr);
        fail |= !mlv_write_hdr(f, (mlv_hdr_t *)&wbal_hdr);
        fail |= mlv_write_vers_blocks(f, mlv_start_timestamp);
    }
    
    /* write all queued blocks, if any */
    uint32_t msg_count = 0;
    msg_queue_count(mlv_block_queue, &msg_count);
    
    for(uint32_t msg = 0; msg < msg_count; msg++)
    {
        mlv_hdr_t *block = NULL;

        /* there is a block in the queue, try to get that block */
        if(!msg_queue_receive(mlv_block_queue, &block, 0))
        {
            fail |= !mlv_write_hdr(f, block);
            free(block);
        }
    }
    
    /* any of the above writes failed, exit */
    if(fail)
    {
        return 0;
    }
    
    int hdr_size = FIO_SeekSkipFile(f, 0, SEEK_CUR);
    
    /* insert a null block so the header size is multiple of 512 bytes */
    mlv_hdr_t nul_hdr;
    mlv_set_type(&nul_hdr, "NULL");
    int padded_size = (hdr_size + sizeof(nul_hdr) + 511) & ~511;
    nul_hdr.blockSize = padded_size - hdr_size;
    if (FIO_WriteFile(f, &nul_hdr, nul_hdr.blockSize) != (int)nul_hdr.blockSize) return 0;
    
    return padded_size;
}

static GUARDED_BY(RawRecTask) int file_size_limit = 0;         /* have we run into the 4GB limit? */
static GUARDED_BY(RawRecTask) int mlv_chunk = 0;               /* MLV chunk index from header */

/* update the frame count and close the chunk */
static REQUIRES(RawRecTask)
void finish_chunk(FILE* f, int thread)
{
    file_hdr[thread].videoFrameCount = chunk_frame_count[thread];
    
    /* call the CBRs which may update fields */
    mlv_rec_call_cbr(MLV_REC_EVENT_BLOCK, (mlv_hdr_t *)&file_hdr[thread]);
     
    FIO_SeekSkipFile(f, 0, SEEK_SET);
    FIO_WriteFile(f, &file_hdr[thread], file_hdr[thread].blockSize);
    FIO_CloseFile(f);
    chunk_frame_count[thread] = 0;
}

/* This saves a group of frames, also taking care of file splitting if required.
   Parameter num_frames is meant for counting the VIDF blocks for updating MLVI header.
 */
static REQUIRES(RawRecTask)
int write_frames(FILE** pf, void* ptr, int group_size, int num_frames, int thread)
{
    FILE* f = *pf;
    
    /* if we know there's a 4GB file size limit and we're about to exceed it, go ahead and make a new chunk */
    if (file_size_limit && written_chunk[thread] + group_size > 0xFFFFFFFF)
     {
        finish_chunk(f, thread);
        get_next_chunk_file_name(raw_movie_filename, ++mlv_chunk, chunk_filename[thread], thread);
        printf("About to reach 4GB limit.\n");
        printf("Creating new chunk: %s\n", chunk_filename[thread]);
        FILE* g = FIO_CreateFile(chunk_filename[thread]);
        if (!g) return 0;
        
        file_hdr[thread].fileNum = mlv_chunk;
        written_chunk[thread] = write_mlv_chunk_headers(g, mlv_chunk, thread);
        written_total[thread] += written_chunk[thread];
        
        if (written_chunk[thread])
        {
            printf("Success!\n");
            *pf = f = g;
        }
        else
        {
            printf("New chunk didn't work. Card full?\n");
            FIO_CloseFile(g);
            FIO_RemoveFile(chunk_filename[thread]);
            mlv_chunk--;
            return 0;
        }
    }
    
    int r = FIO_WriteFile(f, ptr, group_size);

    if (r != group_size) /* 4GB limit or card full? */
    {
        printf("Write error.\n");
        
        /* failed, but not at 4GB limit, card must be full */
        if (written_chunk[thread] + group_size < 0xFFFFFFFF)
        {
            printf("Failed before 4GB limit. Card full?\n");
            /* don't try and write the remaining frames, the card is full */
            if (card_spanning) take_semaphore(queue_sem, 0);
            writing_queue_head = writing_queue_tail;
            if (card_spanning) give_semaphore(queue_sem);
            return 0;
        }
        
        file_size_limit = 1;
        
        /* 5D2 does not write anything if the call failed, but 5D3 writes exactly 4294967295 */
        /* We need to write a null block to cover to the end of the file if anything was written */
        /* otherwise the file could end in the middle of a block */
        int64_t pos = FIO_SeekSkipFile(f, 0, SEEK_CUR);
        if (pos > written_chunk[thread] + 1)
        {
            printf("Covering incomplete block.\n");
            FIO_SeekSkipFile(f, written_chunk[thread], SEEK_SET);
            mlv_hdr_t nul_hdr;
            mlv_set_type(&nul_hdr, "NULL");
            nul_hdr.blockSize = MAX(sizeof(nul_hdr), pos - written_chunk[thread]);
            FIO_WriteFile(f, &nul_hdr, sizeof(nul_hdr));
        }
        
        finish_chunk(f, thread);
         /* try to create a new chunk */
        get_next_chunk_file_name(raw_movie_filename, ++mlv_chunk, chunk_filename[thread], thread);
        printf("Creating new chunk: %s\n", chunk_filename[thread]);
        FILE* g = FIO_CreateFile(chunk_filename[thread]);
        if (!g) return 0;
        
        file_hdr[thread].fileNum = mlv_chunk;
        written_chunk[thread] = write_mlv_chunk_headers(g, mlv_chunk, thread);
        written_total[thread] += written_chunk[thread];
        
        int r2 = written_chunk[thread] ? FIO_WriteFile(g, ptr, group_size) : 0;
        if (r2 == group_size) /* new chunk worked, continue with it */
        {
            printf("Success!\n");
            *pf = f = g;
            written_total[thread] += group_size;
            written_chunk[thread] += group_size;
            chunk_frame_count[thread] += num_frames;
        }
        else /* new chunk didn't work, card full */
        {
            printf("New chunk didn't work. Card full?\n");
            FIO_CloseFile(g);
            FIO_RemoveFile(chunk_filename[thread]);
            mlv_chunk--;
            return 0;
        }
    }
    else
    {
        /* all fine */
        written_total[thread] += group_size;
        written_chunk[thread] += group_size;
        chunk_frame_count[thread] += num_frames;
    }
    
    return 1;
}

extern thunk ErrCardForLVApp_handler;

/* note: called from raw_video_rec_task */
/* vsync does not run at this time, so we can take its role momentarily */
static REQUIRES(LiveViewTask)
void init_vsync_vars()
{
    frame_count = use_h264_proxy() ? -1 : 0;    /* see setparam_cbr */
    capture_slot = -1;
    fullsize_buffer_pos = 0;
    edmac_active = 0;
    skipped_frames = 0;
}

static REQUIRES(RawRecTask) EXCLUDES(settings_sem)
void raw_video_rec_task(uint32_t thread)
{
    //~ console_show();
    
    /* locals */
    FILE* f = 0;
    int named_clip = 0;      /* set once this run has picked a new movie file name */
    int last_block_size = 0; /* for detecting early stops */
    int liveview_hacked = 0;
    int lv_paused_early = 0;   /* Live View was already paused by the early-abort path */
    int lv_pause_deferred = 0; /* normal stop: Live View is paused right before cleanup */
    int stop_cover = 0;        /* V10: the record-stop cover is up (crop_rec_stop_cover) */
    int stop_no_pause = 0;     /* V10 STOP-C: this stop skipped the Live View pause / resume */
    int lv_rec_state_deferred = 0; /* RECORDING flag is cleared late on a normal EOS M stop */
    int last_write_timestamp = 0;    /* last FIO_WriteFile call */        
    int last_processed_frame = 0;
    static int fps;

    written_total[thread] = 0; /* in bytes */
    writing_time[thread] = 0;
    idle_time[thread] = 0;
    measured_write_speed_thread[thread] = 0;

    if (thread == 0)
    {
        /* We are main thread, so set things up... */

        /* make sure preview or raw updates are not running */
        /* (they won't start in RAW_PREPARING, but we might catch them running) */
        take_semaphore(settings_sem, 0);
        raw_recording_state = RAW_PREPARING;
        give_semaphore(settings_sem);

        mlv_rec_call_cbr(MLV_REC_EVENT_PREPARING, NULL);

        /* globals - updated by vsync hook */
        NO_THREAD_SAFETY_CALL(init_vsync_vars)();

        /* globals - updated by RawRecTask or shared */
        for (int t = 0; t < MAX_WRITER_THREADS; ++t) {
            chunk_frame_count[t] = 0;
        }
        mlv_chunk = 0;
        buffer_full = 0;
        pill_compression_ratio = 0;   /* start the pill's averages fresh for each clip */
        pill_write_speed = 0;

        if (lv_dispsize == 10)
        {
            /* assume x10 is for focusing */
            /* todo: detect x5 preset in crop_rec? */
            set_lv_zoom(1);

            if (crop_rec_is_enabled())
            {
                /* our crop_rec for entry-level models work only in x5 mode */
                if (cam_eos_m)
                {
                    set_lv_zoom(5);
                }
            }
        }

        /* note: rec_trigger is implemented via pre_recording */
        pre_record_triggered = !pre_record && !rec_trigger;
        pre_record_first_frame = 0;

        if (use_h264_proxy())
        {
            /* Canon's memory layout WILL change - free our buffers now */
            free_buffers();

            /* start H.264 recording */
            printf("Starting H.264...\n");
            ASSERT(!RECORDING_H264);
            movie_start();

            /* wait until our buffers are reallocated */
            while (shoot_mem_suite == 0 && srm_mem_suite == 0)
            {
                msleep(100);
            }
        }

        /* disable Canon's powersaving (30 min in LiveView) */
        powersave_prohibit();

#ifdef CONFIG_EOSM
        if (!raw_params_ready_for_rec())
        {
            raw_set_dirty();
            if (!raw_update_params_now())
            {
                wait_lv_frames(1);
                if (!raw_update_params())
                {
                    NotifyBox(5000, "Raw detect error");
                    goto cleanup;
                }
            }
        }
#else
        /* wait for two frames to be sure everything is refreshed */
        wait_lv_frames(2);
        
        /* detect raw parameters (geometry, black level etc) */
        raw_set_dirty();
        if (!raw_update_params())
        {
            NotifyBox(5000, "Raw detect error");
            goto cleanup;
        }
#endif

        take_semaphore(settings_sem, 0);
#ifdef CONFIG_EOSM
        if (!shoot_mem_suite)
            realloc_buffers();
        else
        {
            update_resolution_params();
            if (setup_buffers() < 2)
                mlv_rec_warm_buffers();
        }
        if (BPP != 14 || raw_info.bits_per_pixel != 14)
            setup_bit_depth();
#else
        update_resolution_params();
        setup_buffers();
        setup_bit_depth();
#endif
        give_semaphore(settings_sem);

        if (!raw_rec_start_ready())
        {
            NotifyBox(2000, "Live View stabilizing");
            goto cleanup;
        }

        canon_tasks_stopped = 0;
        hack_liveview(0);
        liveview_hacked = 1;

        /* create output file */
        raw_movie_filename = get_next_raw_movie_file_name();
        named_clip = 1;
        strcpy(chunk_filename[thread], raw_movie_filename);
        f = FIO_CreateFile(raw_movie_filename);
        if (!f)
        {
            NotifyBox(5000, "File create error");
            goto cleanup;
        }

        /* V10: the tuned code tables, at 12 / 11 / 10 bit only (they are made for those) */
        lossless_set_tuned_table(tuned_table && OUTPUT_COMPRESSION && !OUTPUT_14BIT);

        /* Need to start the recording of audio before the init of the mlv chunk */
        mlv_rec_call_cbr(MLV_REC_EVENT_STARTING, NULL);

        init_mlv_chunk_headers(&raw_info);
        written_total[thread] = written_chunk[thread] = write_mlv_chunk_headers(f, mlv_chunk, thread);
        if (!written_chunk[thread])
        {
            NotifyBox(5000, "Card Full");
            goto cleanup;
        }

        /* try a sync beep (not very precise, but better than nothing) */
        if(sync_beep)
        {
            beep();
        }

        fps = fps_get_current_x1000();
        if (fps == 0)
        {
            NotifyBox(2000, "Live View not ready");
            goto cleanup;
        }

        /* signal start of recording to the compression task */
        msg_queue_post(compress_mq, INT_MAX);
        
        /* fake recording status, to integrate with other ml stuff (e.g. hdr video */
        set_recording_custom(CUSTOM_RECORDING_RAW);
        
        /* this will enable the vsync CBR and the other task(s) */
        raw_recording_state = pre_record ? RAW_PRE_RECORDING : RAW_RECORDING;
    }

    else if (thread == 1)
    {
        /* In this case we are the SD card thread, so wait for the main one to prepare everything */
        while (raw_recording_state == RAW_PREPARING)
        {
            msleep(10);
        }

        get_next_chunk_file_name(raw_movie_filename, ++mlv_chunk, chunk_filename[thread], thread);

        f = FIO_CreateFile(chunk_filename[thread]);
        if (!f)
        {
            NotifyBox(5000, "File create error");
            goto cleanup;
        }

        written_total[thread] = written_chunk[thread] = write_mlv_chunk_headers(f, mlv_chunk, thread);
    }
    
    /* main recording loop */
    while (RAW_IS_RECORDING && lv)
    {
        if (buffer_full)
        {
            goto abort_and_check_early_stop;
        }
        
        if (use_h264_proxy())
        {
            if (get_shooting_card()->drive_letter[0] == raw_movie_filename[0])
            {
                /* both H.264 and RAW on the same card? */
                /* throttle the raw recording task to make sure H.264 is not starving */
                /* fixme: this is open loop */
                msleep(20);
            }

            /* fixme: not very portable */
            if (get_current_dialog_handler() == &ErrCardForLVApp_handler)
            {
                /* emergency stop - free all resources ASAP to prevent crash */
                /* the video will be incomplete */
                NotifyBox(5000, "Emergency Stop");
                raw_recording_state = RAW_FINISHING;
                wait_lv_frames(2);
                if (card_spanning) take_semaphore(queue_sem, 0);
                writing_queue_head = writing_queue_tail;
                if (card_spanning) give_semaphore(queue_sem);
                break;
            }
        }
        
        /* Take semaphore for working with writing_queue_head */
        if (card_spanning) take_semaphore(queue_sem, 0);

        int w_tail = writing_queue_tail; /* this one can be modified outside the loop, so grab it here, just in case */
        int w_head = writing_queue_head; /* this one is modified only here, but use it just for the shorter name */

        /* writing queue empty? nothing to do */ 
        if (w_head == w_tail)
        {
            if (card_spanning) give_semaphore(queue_sem);
            msleep(10);
            continue;
        }

        int first_slot = writing_queue[w_head];

        /* check whether the first frame was filled by EDMAC (it may be sent in advance) */
        /* we need at least one valid frame */
        
        if (slots[first_slot].status != SLOT_FULL)
        {
            if (card_spanning) give_semaphore(queue_sem);
            msleep(20);
            continue;
        }

        /* group items from the queue in a contiguous block - as many as we can */
        int last_grouped = w_head;
        
        int group_size = 0;
        int meta_slots = 0;
        for (int i = w_head; i != w_tail; INC_MOD(i, COUNT(writing_queue)))
        {
            int slot_index = writing_queue[i];

            if (slots[slot_index].status != SLOT_FULL)
            {
                /* frame not yet ready - stop here */
                ASSERT(i != w_head);
                break;
            }

            /* consistency checks for VIDF slots */
            if (!slots[slot_index].is_meta)
            {
                ASSERT(((mlv_vidf_hdr_t*)slots[slot_index].ptr)->blockSize == (uint32_t) slots[slot_index].size);
                ASSERT(((mlv_vidf_hdr_t*)slots[slot_index].ptr)->frameNumber == (uint32_t) slots[slot_index].frame_number - 1);
                
                if (OUTPUT_COMPRESSION)
                {
                    ASSERT(slots[slot_index].size < max_frame_size);
                }
            }
            else
            {
                /* count the number of slots being non-VIDF */
                meta_slots++;
            }

            /* TBH, I don't care if these are part of the same group or not,
             * as long as pointers are ordered correctly */
            if (slots[slot_index].ptr == slots[first_slot].ptr + group_size)
                last_grouped = i;
            else
                break;
            
            /* a trimmed slot (V10) is written only partly: the group ends with it */
            if (slots[slot_index].write_size)
            {
                group_size += slots[slot_index].write_size;
                break;
            }
            group_size += slots[slot_index].size;
        }

        /* grouped frames from w_head to last_grouped (including both ends) */
        int num_frames = MOD(last_grouped - w_head + 1, COUNT(writing_queue));
        
        int free_slots = count_free_slots();
        
        /* if we are about to overflow, save a smaller number of frames, so they can be freed quicker */
        if (measured_write_speed_thread[thread])
        {
            /* measured_write_speed unit: 0.01 MB/s */
            /* FPS unit: 0.001 Hz */
            /* overflow time unit: 0.1 seconds */
            int overflow_time = free_slots * 1000 * 10 / fps;
            /* better underestimate write speed a little */
            int avg_frame_size = group_size / num_frames;
            int frame_limit = overflow_time * 1024 / 10 * (measured_write_speed_thread[thread] * 85 / 1000) * 1024 / avg_frame_size / 10;
            if (frame_limit >= 0 && frame_limit < num_frames)
            {
                //printf("will overflow in %d.%d seconds; writing %d/%d frames\n", overflow_time/10, overflow_time%10, frame_limit, num_frames);
                num_frames = MAX(1, frame_limit);
            }
        }
        
        int after_last_grouped = MOD(w_head + num_frames, COUNT(writing_queue));
        
        /* remove these frames from the queue */
        writing_queue_head = after_last_grouped;

        /* We are done with writing_queue_head */
        if (card_spanning) give_semaphore(queue_sem);

        /* write queue empty? better search for a new larger buffer */
        if (after_last_grouped == writing_queue_tail)
        {
            force_new_buffer = 1;
        }

        void* ptr = slots[first_slot].ptr;

        /* mark these frames as "writing" */
        /* also recompute group_size, as the group might be smaller than initially selected */
        group_size = 0;
    
        for (int i = w_head; i != after_last_grouped; INC_MOD(i, COUNT(writing_queue)))
        {
            int slot_index = writing_queue[i];

            if (OUTPUT_COMPRESSION && !slots[slot_index].is_meta)
            {
                ASSERT(slots[slot_index].size < max_frame_size);
            }

            if (slots[slot_index].status != SLOT_FULL)
            {
                bmp_printf(FONT_LARGE, 30, 70, "Slot check error");
                beep();
            }

            slots[slot_index].status = SLOT_WRITING;
            group_size += slots[slot_index].write_size ? slots[slot_index].write_size : slots[slot_index].size;
        }

        int t0 = get_ms_clock();
        if (!last_write_timestamp) last_write_timestamp = t0;
        idle_time[thread] += t0 - last_write_timestamp;

        /* save a group of frames and measure execution time */
        if (!write_frames(&f, ptr, group_size, num_frames - meta_slots, thread))
        {
            goto abort;
        }
        
        last_write_timestamp = get_ms_clock();
        writing_time[thread] += last_write_timestamp - t0;

        /* for detecting early stops */
        last_block_size = MOD(after_last_grouped - w_head, COUNT(writing_queue));

        /* mark these frames as "free" so they can be reused */
        for (int i = w_head; i != after_last_grouped; INC_MOD(i, COUNT(writing_queue)))
        {
            if (i == writing_queue_tail)
            {
                bmp_printf( FONT_MED, 30, 110, 
                    "Queue overflow"
                );
                beep();
            }
            
            int slot_index = writing_queue[i];

            if (!slots[slot_index].is_meta)
            {
                if (frame_check_saved(slot_index) != 1)
                {
                    bmp_printf( FONT_MED, 30, 110, 
                        "Data corruption at slot %d, frame %d ", slot_index, slots[slot_index].frame_number
                    );
                    beep();
                }
                
                //Disable for eosm. WOrks good anyway
               // if (slots[slot_index].frame_number != last_processed_frame + 1)
               // {
                    /* FIXME: Frame order error is always presented when using Card Spanning, does frame order matter in this case? */
                 //   if (!card_spanning)
                 //   {
                 //       bmp_printf( FONT_MED, 30, 110,
                  //      "Frame order error: slot %d, frame %d, expected %d ", slot_index, slots[slot_index].frame_number, last_processed_frame + 1
                    //    );
                    //    beep();
                   // }
               // }
                last_processed_frame++;
            }
            else
            {
                slots[slot_index].is_meta = 0;
            }
            
            free_slot(slot_index);
        }

        /* error handling */
        if (0)
        {
abort:
            last_block_size = 0; /* ignore early stop check */

abort_and_check_early_stop:

            if (!RECORDING_H264 && thread == 0)
            {
#ifndef CONFIG_EOSM
                /* faster writing speed that way */
                PauseLiveView();
                lv_paused_early = 1;
#endif
            }

            if (last_block_size > 3)
            {
                bmp_printf( FONT_MED, 30, 90, 
                    "Early stop (%d). Should have recorded a few more frames.", last_block_size
                );
                beep_times(last_block_size);
            }
            else
            {
                bmp_printf( FONT_MED, 30, 90, 
                    "Movie recording stopped automagically         "
                );
                /* this is error beep, not audio sync beep */
                beep_times(2);
            }
            break;
        }
    }

    /* make sure the user doesn't rush to turn off the camera or something */
    gui_uilock(UILOCK_EVERYTHING);
    
    /* done, this will stop the vsync CBR and the copying task */
    raw_recording_state = RAW_FINISHING;
    if (thread == 0)
    {
        stop_ev_count = 0;      /* a new stop: earlier unwritten events go */
        mlv_lite_stop_event("capture stopped", lv_paused_early);
    }
    mlv_rec_call_cbr(MLV_REC_EVENT_STOPPING, NULL);

    /* wait until the other tasks calm down */
#ifdef CONFIG_EOSM
    wait_lv_frames(0);
#else
    wait_lv_frames(2);
#endif

    /* signal end of recording to the compression task */
    msg_queue_post(compress_mq, INT_MIN);
    
#ifndef CONFIG_EOSM
    if (cam_eos_m && !lv_paused_early && !RECORDING_H264 && thread == 0)
    {
        /* Normal stop on the EOS M: keep the "recording" state on until the
         * last frames are written and Live View is paused/resumed.  Clearing
         * it now makes the bit-depth analog gain go back to normal while the
         * Live View brightening for 10/11/12-bit is still applied, which
         * shows as a washed-out preview for a moment.  It is cleared in the
         * cleanup block, right before the Pause/Resume cycle. */
        lv_rec_state_deferred = 1;
    }
    else
#endif
    set_recording_custom(CUSTOM_RECORDING_NOT_RECORDING);

#ifndef CONFIG_EOSM
    if (!RECORDING_H264 && thread == 0)
    {
        if (cam_eos_m && !lv_paused_early)
        {
            /* Normal stop on the EOS M: keep Live View running while the last
             * frames are written (capture has already stopped), so the screen
             * is not black for the whole write-out.  Canon still needs the
             * usual pause/resume cycle to restore its exposure and button
             * state, so that is done right before cleanup instead. */
            lv_pause_deferred = 1;
        }
        else
        {
            /* faster writing speed that way */
            PauseLiveView();
        }

        /* PauseLiveView breaks UI locks - why? */
        gui_uilock(UILOCK_EVERYTHING);
    }
#endif
    
    /* write all queued blocks, if any */
    uint32_t msg_count = 0;
    msg_queue_count(mlv_block_queue, &msg_count);
    
    for(uint32_t msg = 0; msg < msg_count; msg++)
    {
        mlv_hdr_t *block = NULL;

        /* there is a block in the queue, try to get that block */
        if(!msg_queue_receive(mlv_block_queue, &block, 0))
        {
            /* when this block will get written, call the CBR */
            mlv_rec_call_cbr(MLV_REC_EVENT_BLOCK, block);
            
            /* use the write func to write the block */
            write_frames(&f, block, block->blockSize, 0, thread);
            
            /* free the block */
            free(block);
        }
    }

    if (thread == 0)
    {
        /* write remaining frames */
        /* H.264: we will be recording black frames during this time,
        * so there shouldn't be any starving issues - at least in theory */
        for (; writing_queue_head != writing_queue_tail; INC_MOD(writing_queue_head, COUNT(writing_queue)))
        {
            /* Film Edge: no "Flushing buffers..." message (it only flashes by) */
            int slot_index = writing_queue[writing_queue_head];

            if (slots[slot_index].status != SLOT_FULL)
            {
                bmp_printf( FONT_MED, 30, 110, 
                    "Slot %d: frame %d not saved ", slot_index, slots[slot_index].frame_number
                );
                beep();
            }

            /* video frame consistency checks only for VIDF */
            if(!slots[slot_index].is_meta)
            {
                if (frame_check_saved(slot_index) != 1)
                {
                    bmp_printf( FONT_MED, 30, 110, 
                        "Data corruption at slot %d, frame %d ", slot_index, slots[slot_index].frame_number
                    );
                    beep();
                }

                if (slots[slot_index].frame_number != last_processed_frame + 1 && !card_spanning) /* Why does the order matter!?? */
                {
                    bmp_printf( FONT_MED, 30, 110, 
                        "Frame order error: slot %d, frame %d, expected %d ", slot_index, slots[slot_index].frame_number, last_processed_frame + 1
                    );
                    beep();
                }
                last_processed_frame++;
                
                /* if it's a VIDF, then it should be smaller than the max frame size when compression is enabled */
                if (OUTPUT_COMPRESSION)
                {
                    ASSERT(slots[slot_index].size < max_frame_size);
                }
            }
            
            slots[slot_index].status = SLOT_WRITING;
            
            if (indicator_display == INDICATOR_RAW_BUFFER) show_buffer_status();
            if (!write_frames(&f, slots[slot_index].ptr,
                    slots[slot_index].write_size ? slots[slot_index].write_size : slots[slot_index].size,   /* V10: trimmed */
                    slots[slot_index].is_meta ? 0 : 1, thread))
            {
                NotifyBox(5000, (thread == 0) ? "Card Full" : "SD Card Full");
                beep();
                break;
            }
            free_slot(slot_index);
        }
    }

    if (!written_total[thread] || !f)
    {
        bmp_printf( FONT_MED, 30, 110, 
            "Nothing saved, card full maybe."
        );
        beep_times(3);
        msleep(2000);
    }

cleanup:
#ifndef CONFIG_EOSM
    if (lv_pause_deferred)
    {
        /* everything is written: do the pause that normally comes first */
        lv_pause_deferred = 0;
        mlv_lite_stop_event("write-out done", 0);
        if (lv_rec_state_deferred)
        {
            lv_rec_state_deferred = 0;
            set_recording_custom(CUSTOM_RECORDING_NOT_RECORDING);
            mlv_lite_stop_event("recording state cleared", 0);
        }
        if (FG_STOP_NO_PAUSE && !canon_tasks_stopped)
        {
            /* STOP-C: Live View keeps running; the ResumeLiveView below is skipped too */
            stop_no_pause = 1;
            mlv_lite_stop_event("pause skipped (speed boost)", small_hacks);
        }
        else
        {
            stop_cover = crop_rec_stop_cover(0);
            mlv_lite_stop_event("pause requested (speed boost)", small_hacks);
            PauseLiveView();
            mlv_lite_stop_event("paused", 0);
            crop_rec_stop_cover(1);
        }
        gui_uilock(UILOCK_EVERYTHING);
    }
#endif
    if (f) finish_chunk(f, thread);
    if (!written_total[thread])
    {
        /* Only touch the movie file name if this run actually chose one.  An early
         * abort ("Raw detect error", "LiveView stabilizing", ...) jumps here before
         * a name is picked, when raw_movie_filename is still NULL or still names the
         * previous (good) clip: removing it would delete that clip, or write to NULL. */
        if (named_clip)
        {
            FIO_RemoveFile(raw_movie_filename);
            raw_movie_filename[0] = 0;
        }
        else if (f)
        {
            /* second (SD card) writer thread: remove only its own empty chunk */
            FIO_RemoveFile(chunk_filename[thread]);
        }
    }
    
    if (thread == 0) /* Only do this part of cleanup on main thread */
    {
#ifdef CONFIG_EOSM
        hist_invalidate_r2ev_cache();
        preview_dirty = 0;
        raw_set_dirty();
        if (!raw_update_params_now())
        {
            wait_lv_frames(1);
            raw_update_params();
        }
#endif

        take_semaphore(settings_sem, 0);
#ifdef CONFIG_EOSM
        if (!use_h264_proxy())
        {
            /* keep Canon memory suites allocated for fast record restart */
            reset_buffer_slots();
            eosm_slot_rewarm_pending = 1;
        }
        else
            free_buffers();
        if (raw_info.bits_per_pixel != 14)
            restore_bit_depth();
#else
        free_buffers();
        if (thread == 0) mlv_lite_stop_event("memory freed", 0);
        restore_bit_depth();
        if (thread == 0) mlv_lite_stop_event("bit depth restored", raw_info.bits_per_pixel);
#endif
        give_semaphore(settings_sem);

        /* everything saved, we can unlock the buttons */
        gui_uilock(UILOCK_NONE);

        if (liveview_hacked)
        {
            hack_liveview(1);
            if (WillSuspendAeWbTask) WillSuspendAeWbTask = 0;
        }
        
        /* re-enable powersaving  */
        powersave_permit();

        if (use_h264_proxy() && RECORDING_H264 &&
            get_current_dialog_handler() != &ErrCardForLVApp_handler)
        {
            /* stop H.264 recording */
            printf("Stopping H.264...\n");
            movie_end();
            while (RECORDING_H264) msleep(100);
            printf("H.264 stopped.\n");
        }

#ifndef CONFIG_EOSM
        if (stop_no_pause)
            mlv_lite_stop_event("resume skipped", 0);
        else
        {
            mlv_lite_stop_event("resume requested", 0);
            ResumeLiveView();
            mlv_lite_stop_event("resumed", 0);
        }
        if (stop_cover)
            crop_rec_stop_cover(2);
#endif

        if (crop_rec_is_enabled())
        {
#ifndef CONFIG_EOSM
            if (cam_eos_m)
            {
                /* Used to bounce the zoom here (x5 -> x1 -> x5) every time,
                 * which made the screen flash dark.  Ask crop_rec to check
                 * the Live View state instead; it only bounces the zoom if
                 * Live View did not come back healthy. */
                if (lv_dispsize == 5)
                {
                    crop_rec_request_lv_check();
                    mlv_lite_stop_event("check requested", 0);
                }
                else
                    mlv_lite_stop_event("no check (not x5)", lv_dispsize);
            }
#endif
        }

        raw_recording_state = RAW_IDLE;

#ifndef CONFIG_EOSM
        /* Live View is coming back at x5: keep Canon's overlay (its x5 box and arrows) off while
         * it settles, as after closing a menu.  It flashed between the stop and the preview. */
        if (cam_eos_m && lv)
            idle_kill_flicker_after_menu();
        /* V10: under the record-stop cover, crop_rec lifts it straight to the finished frame and
         * redraws ML's own things then (a redraw now would wipe the black for a moment) */
        if (!stop_cover)
            redraw();
#endif

        mlv_rec_call_cbr(MLV_REC_EVENT_STOPPED, NULL);
    }
}

static REQUIRES(GuiMainTask)
void raw_start_stop()
{
    if (!RAW_IS_IDLE)
    {
        printf("Stopping raw recording...\n");
        raw_recording_state = RAW_FINISHING;
        beep();
    }
    else
    {
        printf("Starting raw recording...\n");
        /* raw_rec_task will change state to RAW_PREPARING */
        gui_stop_menu();
        task_create("raw_rec_task", 0x19, 0x1000, raw_video_rec_task, (void*)0);

        /* Create second thread for SD card with a bit less priority */
        if (card_spanning)
        task_create("raw_rec_task", 0x1a, 0x1000, raw_video_rec_task, (void*)1); 
    }
}

static MENU_SELECT_FUNC(raw_playback_start)
{
    if (RAW_IS_IDLE)
    {
        if (!raw_movie_filename[0])
        {
            bmp_printf(FONT_MED, 20, 50, "Please record a movie first.");
            return;
        }
        mlv_play_file(raw_movie_filename);
    }
}

static MENU_UPDATE_FUNC(raw_playback_update)
{
    if ((thunk)mlv_play_file == (thunk)ret_0)
        MENU_SET_WARNING(MENU_WARN_NOT_WORKING, "You need to load the mlv_play module.");
    
    if (raw_movie_filename[0])
        MENU_SET_VALUE(raw_movie_filename + 17);
    else
        MENU_SET_WARNING(MENU_WARN_NOT_WORKING, "Record a video clip first.");
}

static MENU_UPDATE_FUNC(small_hacks_update)
{
    MENU_SET_ENABLED(1);

    if (video_mode_crop && small_hacks >= 2)
    {
        /* Advice only — keep Small Hacks adjustable with L/R arrows. */
        MENU_SET_WARNING(MENU_WARN_ADVICE, "Max does not work with Movie crop mode.");
        MENU_SET_VALUE("ON");
    }
    
    if (use_h264_proxy() && small_hacks >= 2)
    {
        MENU_SET_WARNING(MENU_WARN_ADVICE, "Max does not work with H.264 proxy.");
        MENU_SET_VALUE("ON");
    }
}

/* Settings panel (EOS M slim): Small Hacks Off/On/More. */
static struct menu_entry slim_small_hacks_menu[] =
{
    {
        .name     = "Speed Boost",
        .priv     = &small_hacks,
        .max      = 2,
        .update   = small_hacks_update,
        .choices  = CHOICES("OFF", "ON", "Max"),
        .edit_mode = EM_INLINE_ADJUST,
        .icon_type = IT_DICE,
        .help     = "Turns off some Canon tasks to speed up card writing.",
        .help2    = "ON: slower Canon screen, no auto exposure or WB. Max: also locks WB and exposure.",
    },
};

/* Movie panel (EOS M slim): Kill Global Draw — same as RAW video submenu. */
static struct menu_entry slim_rec_border_menu[] =
{
    {
        .name      = "REC Border",
        .priv      = &rec_border,
        .max       = 1,
        .choices   = CHOICES("OFF", "ON"),
        .edit_mode = EM_INLINE_ADJUST,
        .icon_type = IT_BOOL,
        .help      = "Red border around the screen while recording.",
        .help2     = "Easy to see on an external monitor.",
    },
};

static struct menu_entry slim_tuned_table_menu[] =
{
    {
        .name      = "Compression",
        .priv      = &tuned_table,
        .max       = 1,
        .choices   = CHOICES("Canon", "Adaptive"),
        .edit_mode = EM_INLINE_ADJUST,
        .icon_type = IT_DICE,
        .help      = "Adaptive: picks the best of three Huffman tables for each frame.",
        .help2     = "Still lossless (same pixels); smaller files at 10 and 11-bit. 14-bit always uses Canon's.",
    },
};

static struct menu_entry slim_clip_names_menu[] =
{
    {
        .name      = "Clip Names",
        .priv      = &clip_names,
        .max       = 8,
        .choices   = CHOICES("M01-1234", "A001C001", "B001C001", "C001C001", "D001C001",
                             "E001C001", "F001C001", "G001C001", "H001C001"),
        .edit_mode = EM_INLINE_ADJUST,
        .icon_type = IT_DICE,
        .help      = "M01-1234: named from the date and time. A001C001: camera letter, reel, clip.",
        .help2     = "The reel goes up by one on each new (empty) card.",
    },
};

static struct menu_entry slim_kill_gd_menu[] =
{
    {
        .name      = "Hide Overlays in REC",
        .priv      = &kill_gd,
        .max       = 1,
        .choices   = CHOICES("OFF", "ON"),
        .edit_mode = EM_INLINE_ADJUST,
        .icon_type = IT_DICE,
        .help      = "Hide the overlays while recording.",
        .help2     = "Can help recording speed. Some previews need the overlays.",
    },
};


static struct menu_entry raw_video_menu[] =
{
    {
        .name = "RAW video",
        .priv = &raw_video_enabled,
        .max = 1,
        .update = raw_main_update,
        .submenu_width = 710,
        .depends_on = DEP_LIVEVIEW | DEP_MOVIE_MODE,
        .help = "Record RAW video (MLV format, lossless compression, basic metadata).",
        .help2 = "Press Live View to start recording.",
        .children =  (struct menu_entry[]) {
            {
                .name = "Resolution",
                .priv = &resolution_index_x,
                .max = COUNT(resolution_presets_x) - 1,
                .select = resolution_change_fine_value,
                .update = resolution_update,
                .choices = RESOLUTION_CHOICES_X,
            },
            {
                .name = "Aspect ratio",
                .priv = &aspect_ratio_index,
                .max = COUNT(aspect_ratio_presets_num) - 1,
                .update = aspect_ratio_update,
                .choices = aspect_ratio_choices,
            },
            {
                .name       = "Data format",
                .priv       = &output_format,
                .max        = 5,
                .update     = output_format_update,
                .choices    = CHOICES(
                                "14-bit",
                                "12-bit",
                                "10-bit",
                                "14-bit lossless",
                                "12-bit lossless",
                                "11...8-bit lossless",
                              ),
                .help       = "Choose the output format (bit depth, compression) for the raw stream:",
                .shidden = 1,//No need to keep this in here
                .help2      = "14-bit: native uncompressed format used in Canon firmware.\n"
                              "12-bit: uncompressed, 2 LSB trimmed (nearly lossless on current sensor).\n"
                              "10-bit: uncompressed, 4 LSB trimmed (small loss of detail in shadows).\n"
                              "14-bit compressed with Canon's Lossless JPEG. Recommended ISO < 100.\n"
                              "Signal divided by 4 before compression. Recommended ISO 100-1600.\n"
                              "Signal divided by 8/16/32/64 before compression, depending on ISO.\n"
            },
            {
                .name = "Preview",
                .priv = &preview_mode,
                .max = 3,
                .update = preview_mode_update,
                .choices = CHOICES("Auto", "Real-time", "Framing", "Frozen LV"),
                .help  = "Raw video preview (long half-shutter press to override):",
                .help2 = "Auto: ML chooses what's best for each video mode\n"
                         "Plain old Live View (color and real-time). Framing is not always correct.\n"
                         "Slow (not real-time) and low-resolution, but has correct framing.\n"
                         "Freeze Live View for more speed; uses 'Framing' preview if Overlays ON.\n",
                .depends_on = DEP_GLOBAL_DRAW,
            },
            {
                .name = "Preview toggle",
                .priv = &preview_toggle,
                .max = 1,
                .choices = CHOICES("OFF", "Half-shutter"),
                .help = "Switch among Framing and Real-Time preview on half-shutter press.",
                .shidden = 1,
            },
            {
                .name = "Hide Overlays in REC",
                .priv = &kill_gd,
                .max = 1,
                .choices = CHOICES("OFF", "ON"),
                .help = "Hide the overlays while recording.",
                .help2 = "Can help recording speed. Some previews need the overlays.",
            },
            {
                .name    = "Pre-record",
                .priv    = &pre_record,
                .max     = 10,
                .update  = pre_recording_update,
                .help    = "Pre-records a few seconds of video into memory, discarding old frames.",
                .help2   = "Press REC twice: 1 - to start pre-recording, 2 - for normal recording.",
            },
            {
                .name    = "Rec trigger",
                .priv    = &rec_trigger,
                .max     = 3,
                .choices = CHOICES("OFF", "Half-shutter: start/pause", "Half-shutter: hold", "Half-shutter: pre only"),
                .help    = "Use external trigger to start/pause recording within a video clip.",
                .help2   = "Disabled (press REC as usual).\n"
                           "Press half-shutter to start/pause recording within the current clip.\n"
                           "Press and hold the shutter halfway to record (e.g. for short events).\n"
                           "Half-shutter to save only the pre-recorded frames (at least 1 frame).\n",
            },
            {
                .name = "Card Spanning",
                .priv = &card_spanning,
                .max = 1,
                .help  = "Span video file over cards to use SD+CF write speed.",
                .help2 = "Increases write speed performance.",
            },
            {
                .name = "Digital dolly",
                .priv = &dolly_mode,
                .max = 1,
                .help = "Smooth panning of the recording window (software dolly).",
                .help2 = "Use arrow keys (joystick) to move the window.",
                .advanced = 1,
            },
            {
                .name   = "H.264 proxy",
                .priv   = &h264_proxy_menu,
                .max    = 1,
                .update = h264_proxy_update,
                .help   = "Record a H.264 video at the same time.",
                .help2  = "For best performance, record H.264 on SD and RAW on CF.",
                .advanced = 1,
            },
            {
                .name = "Card warm-up",
                .priv = &warm_up,
                .max = 7,
                .choices = CHOICES("OFF", "16 MB", "32 MB", "64 MB", "128 MB", "256 MB", "512 MB", "1 GB"),
                .help  = "Write a large file on the card at camera startup.",
                .help2 = "Some cards seem to get a bit faster after this.",
            },
            {
                .name = "Use SRM memory",
                .priv = &use_srm_memory,
                .max = 1,
                .help = "Allocate memory from SRM job buffers (normally used for still capture).",
                .help2 = "Side effect: will show BUSY on the screen and might affect other functions.",
                .advanced = 1,
            },
            {
                .name     = "Small hacks",
                .priv     = &small_hacks,
                .max      = 3,
                .update     = small_hacks_update,
                .choices  = CHOICES("OFF", "ON", "More", "All"),
                .help     = "Disable some tasks, helps with increasing write speeed performance.",
                .help2    = "\n"
                            "Slow down Canon GUI, disable auto exposure, white balance...\n"
                            "+ Suspend white balance and exposure task. Locks WB/Exposure!\n"
                            "+ Disable some of Live View streams.\n",
            },
            {
                .name = "Show graph",
                .priv = &show_graph,
                .choices = CHOICES("OFF", "Buffers", "Buffer usage"),
                .max = 2,
                .help = "Displays a graph of the current buffer usage and expected frames.",
                .advanced = 1,
            },
            {
                .name = "Sync beep",
                .priv = &sync_beep,
                .max    = 1,
                .help = "Beeps on recording start for better sync.",
                .advanced = 1,
            },
            {
                .name   = "Show EDMAC",
                .priv   = &show_edmac,
                .max    = 1,
                .help   = "Plots the EDMAC read/write pointers within the source raw buffer.",
                .help2  = "If green (RD) is always above red (WR), it's safe to use single-buffering.",
                .advanced = 1,
            },
            {
                .name = "Playback",
                .select = raw_playback_start,
                .update = raw_playback_update,
                .icon_type = IT_ACTION,
                .help = "Play back the last raw video clip.",
            },
            MENU_ADVANCED_TOGGLE,
            MENU_EOL,
        },
    }
};


/* Half-Shutter Record: set when a half-press was used as the REC key, so only then is the matching
 * release swallowed (otherwise Canon would see a release without its press, or the reverse). */
static int shutter_rec_press_taken = 0;

static REQUIRES(GuiMainTask)
unsigned int raw_rec_keypress_cbr(unsigned int key)
{
    if (key == MODULE_KEY_UNPRESS_HALFSHUTTER && shutter_rec_press_taken)
    {
        shutter_rec_press_taken = 0;
        return 0;
    }

    if (!raw_video_enabled)
        return 1;

    if (!is_movie_mode())
        return 1;

    /* keys are only hooked in LiveView */
    if (!liveview_display_idle() && !RECORDING_RAW)
        return 1;

    /* if you somehow managed to start recording H.264, let it stop */
    if (RECORDING_H264 && !use_h264_proxy())
        return 1;
    
    /* block the zoom key while recording */
    if (!RAW_IS_IDLE && key == MODULE_KEY_PRESS_ZOOMIN)
        return 0;

    /* Settings -> Half-Shutter Record (EOS M): a half-press of the shutter button starts/stops
     * recording, like the REC key (a full press is not reported to ML).  The release is
     * swallowed so Canon does not see half of the pair. */
    int shutter_rec = crop_rec_shutter_record();

    int rec_key_pressed = (key == MODULE_KEY_LV || key == MODULE_KEY_REC ||
                           (shutter_rec && key == MODULE_KEY_PRESS_HALFSHUTTER));
    
    if (rec_key_pressed)
    {
        printf("REC key pressed.\n");
        if (key == MODULE_KEY_PRESS_HALFSHUTTER)
            shutter_rec_press_taken = 1;

        if (!compress_mq)
        {
            /* not initialized; block the event */
            return 0;
        }

        switch(raw_recording_state)
        {
            case RAW_IDLE:
            case RAW_RECORDING:
                raw_start_stop();
                break;
            
            case RAW_PRE_RECORDING:
            {
                if (rec_trigger) {
                    /* use the external trigger for pre-recording */
                    raw_start_stop();
                } else {
                    /* use REC key to trigger pre-recording */
                    pre_record_triggered = 1;
                }
                break;
            }
        }
        return 0;
    }

    /* half-shutter trigger keys */
    if (RAW_IS_RECORDING)
    {
        if (key == MODULE_KEY_PRESS_HALFSHUTTER)
        {
            switch (rec_trigger)
            {
                case REC_TRIGGER_HALFSHUTTER_START_STOP:
                {
                    pre_record_triggered = !pre_record_triggered;
                    break;
                }

                case REC_TRIGGER_HALFSHUTTER_HOLD:
                case REC_TRIGGER_HALFSHUTTER_PRE_ONLY:
                {
                    pre_record_triggered = 1;
                    break;
                }
            }
        }
        
        if (key == MODULE_KEY_UNPRESS_HALFSHUTTER)
        {
            switch (rec_trigger)
            {
                case REC_TRIGGER_HALFSHUTTER_HOLD:
                    pre_record_triggered = 0;
                    break;
            }
        }
    }
    
    /* panning (with arrow keys) */
    if (FRAMING_PANNING)
    {
        switch (key)
        {
            case MODULE_KEY_PRESS_LEFT:
                frame_offset_delta_x -= 8;
                return 0;
            case MODULE_KEY_PRESS_RIGHT:
                frame_offset_delta_x += 8;
                return 0;
            case MODULE_KEY_PRESS_UP:
                frame_offset_delta_y -= 2;
                return 0;
            case MODULE_KEY_PRESS_DOWN:
                frame_offset_delta_y += 2;
                return 0;
            case MODULE_KEY_PRESS_DOWN_LEFT:
                frame_offset_delta_y += 2;
                frame_offset_delta_x -= 8;
                return 0;
            case MODULE_KEY_PRESS_DOWN_RIGHT:
                frame_offset_delta_y += 2;
                frame_offset_delta_x += 8;
                return 0;
            case MODULE_KEY_PRESS_UP_LEFT:
                frame_offset_delta_y -= 2;
                frame_offset_delta_x -= 8;
                return 0;
            case MODULE_KEY_PRESS_UP_RIGHT:
                frame_offset_delta_y -= 2;
                frame_offset_delta_x += 8;
                return 0;
            case MODULE_KEY_JOY_CENTER:
                /* first click stop the motion, second click center the window */
                if (frame_offset_delta_x || frame_offset_delta_y)
                {
                    frame_offset_delta_y = 0;
                    frame_offset_delta_x = 0;
                }
                else
                {
                    frame_offset_y = 0;
                    frame_offset_x = 0;
                }
        }
    }
    
    return 1;
}

static REQUIRES(GuiMainTask)
unsigned int raw_rec_keypress_cbr_raw(unsigned int raw_event)
{
    struct event * event = (struct event *) raw_event;

    if (use_h264_proxy())
    {
        if (RAW_IS_PREPARING || RAW_IS_FINISHING)
        {
            /* some of these events are for starting/stopping H.264 */
            /* fixme: which ones exactly? */
            printf("Pass event %d %s\n", event->param, IS_FAKE(event) ? "(fake)" : "");
            return 1;
        }
    }

    int key = module_translate_key(event->param, MODULE_KEY_PORTABLE);
    return raw_rec_keypress_cbr(key);
}

static int preview_dirty = 0;

/* EOS M slim: INFO Button → framing (low-res correct framing, like Preview → Framing). */
static int slim_info_framing_active = 0;

void mlv_lite_info_framing_toggle(void)
{
    slim_info_framing_active = !slim_info_framing_active;
    if (!slim_info_framing_active && preview_dirty)
    {
#ifndef CONFIG_EOSM
        raw_invalidate_lv_calibration();
#endif
        preview_dirty = 0;
    }
    redraw();
    NotifyBox(2000, slim_info_framing_active ? "Framing preview" : "Real-time preview");
}

void mlv_lite_info_framing_reset(void)
{
    slim_info_framing_active = 0;
}

static int raw_rec_should_preview(void)
{
    if (!raw_video_enabled) return 0;
    if (!is_movie_mode()) return 0;

    /* Dual ISO Normal: Canon preview when idle; avoid striped raw preview while recording. */
    if (dual_iso_skip_raw_preview())
        return 0;

    /* keep x10 mode unaltered, for focusing */
    if (lv_dispsize == 10) return 0;

    /* EOS M Settings → INFO Button = Framing: toggle ML framing vs real-time LV.
     * Framing is entry 5 in crop_rec's INFO list (OFF, Histogram, Waveform, Zebras,
     * False Color, Framing, Quick Panel) - keep this number in step with crop_rec.c. */
    if (cam_eos_m && INFO_button == 5)
        return slim_info_framing_active;

    /* framing is incorrect in modes with high resolutions
     * (e.g. x5 zoom, crop_rec) */
    int raw_active_width = raw_info.active_area.x2 - raw_info.active_area.x1;
    int raw_active_height = raw_info.active_area.y2 - raw_info.active_area.y1;
    int framing_incorrect =
        raw_active_width > 2000 ||
        raw_active_height > (video_mode_fps <= 30 ? 1300 : 720);

    /* some modes have Canon preview totally broken */
    int preview_broken = (lv_dispsize == 1 && raw_active_width > 2000);

    int prefer_framing_preview = 
        (res_x < max_res_x * 80/100) ? 1 :  /* prefer correct framing instead of large black bars */
        (res_x*9 < res_y*16)         ? 1 :  /* tall aspect ratio -> prevent image hiding under info bars*/
        (framing_incorrect)          ? 1 :  /* use correct framing in modes where Canon preview is incorrect */
                                       0 ;  /* otherwise, use plain LiveView */

    /* only override on long half-shutter press, when not autofocusing */
    /* todo: move these in core, with a proper API */
    static int long_halfshutter_press = 0;
    static int last_hs_unpress = 0;
    static int autofocusing = 0;

    if (!get_halfshutter_pressed())
    {
        autofocusing = 0;
        long_halfshutter_press = 0;
        last_hs_unpress = get_ms_clock();
    }
    else
    {
        if (lv_focus_status == 3)
        {
            autofocusing = 1;
        }
        if (get_ms_clock() - last_hs_unpress > 500)
        {
            long_halfshutter_press = 1;
        }
    }

    if (autofocusing)
    {
        /* disable our preview during autofocus */
        return 0;
    }

    /* disable preview toggle on half shutter press when real-time preview is selected */
    if (!preview_toggle && PREVIEW_CANON)
    {
        return 0;
    }

    if (PREVIEW_AUTO)
    {
        /* half-shutter overrides default choice */
        if (preview_broken) return 1;
        return prefer_framing_preview ^ long_halfshutter_press;
    }
    else if (PREVIEW_CANON)
    {
        return long_halfshutter_press;
    }
    else if (PREVIEW_ML)
    {
        return !long_halfshutter_press;
    }
    else if (PREVIEW_HACKED)
    {
        if (preview_broken) return 1;
        return (RAW_IS_RECORDING || prefer_framing_preview)
            ^ long_halfshutter_press;
    }
    
    return 0;
}

static REQUIRES(LiveVHiPrioTask) EXCLUDES(settings_sem)
unsigned int raw_rec_update_preview(unsigned int ctx)
{
    if (!compress_mq) return 0;

    /* just say whether we can preview or not */
    if (ctx == 0)
    {
        int enabled = raw_rec_should_preview();
        if (!enabled && preview_dirty)
        {
#ifdef CONFIG_EOSM
            preview_dirty = 0;
#else
            raw_invalidate_lv_calibration();
            preview_dirty = 0;
#endif
        }
        return enabled;
    }

    /* only consider speed when the recorder is actually busy */
    int queued_frames = MOD(writing_queue_tail - writing_queue_head, COUNT(writing_queue));
    int need_for_speed = (RAW_IS_RECORDING) && (
        (PREVIEW_HACKED && queued_frames > valid_slot_count / 8) ||
        (queued_frames > valid_slot_count / 4)
    );

    struct display_filter_buffers * buffers = (struct display_filter_buffers *) ctx;

    /* fixme: any call to raw_update_params() from another task
     * will reset the preview window (possibly during our preview)
     * resulting in some sort of flicker.
     * We'll take care of our own updates with settings_sem.
     * Raw overlays (histogram etc) seem to be well-behaved. */
    take_semaphore(settings_sem, 0);

    raw_set_preview_rect(skip_x, skip_y, res_x, res_y, 1);
    raw_force_aspect_ratio(0, 0);

    /* when recording, preview both full-size buffers,
     * to make sure it's not recording every other frame */
    static int fi = 0;
    fi = !fi;

    raw_preview_fast_ex(
        RAW_IS_RECORDING ? fullsize_buffers[fi] : (void*)-1,
        PREVIEW_HACKED && RAW_IS_RECORDING ? (void*)-1 : buffers->dst_buf,
        -1,
        -1,
        RAW_IS_RECORDING ? RAW_PREVIEW_GRAY_ULTRA_FAST : RAW_PREVIEW_COLOR_HALFRES
    );


    give_semaphore(settings_sem);

    /* be gentle with the CPU, save it for recording (especially if the buffer is almost full) */
    msleep(
           (need_for_speed)
           ? ((queued_frames > valid_slot_count / 2) ? 416 : 208)
           : 20
    );

    preview_dirty = 1;
    return 1;
}

static struct lvinfo_item info_items[] = {
    /* Top bar */
    {
        .name = "Rec. Status",
        .which_bar = LV_TOP_BAR_ONLY,
        .update = recording_status,
        .preferred_position = 50,
        .priority = 10,
    }
};

/* ---- Saved settings -----------------------------------------------------------
 * Every saved setting is listed in MODULE_CONFIGS at the end of this file.  The table gives
 * the range each one can really have (taken from the menus); a value outside its range is
 * reset to the one in the last column.  Several of these are used directly as an index into
 * a table (resolution, aspect ratio, film format), so a damaged value must never get through.
 */
static const struct setting_range raw_settings[] = {
    SETTING(raw_video_enabled,   0, 1, 1),
    SETTING(resolution_index_x,  0, COUNT(resolution_presets_x) - 1, 11),
    SETTING(res_x_fine,      -2048, 2048, 0),
    SETTING(aspect_ratio_index,  0, COUNT(aspect_ratio_presets_num) - 1, 17),
    SETTING(film_format_index,   0, FILM_FRAME_COUNT - 1, 0),
    SETTING(measured_write_speed, 0, 100000, 0),
    SETTING(pre_record,          0, 10, 0),
    SETTING(rec_trigger,         0, 3, 0),
    SETTING(card_spanning,       0, 1, 0),
    SETTING(dolly_mode,          0, 1, 0),
    SETTING(preview_mode,        0, 3, 1),
    SETTING(preview_toggle,      0, 1, 0),
    SETTING(warm_up,             0, 7, 0),
    SETTING(use_srm_memory,      0, 1, 1),
    SETTING(small_hacks,         0, 3, 1),
    SETTING(kill_gd,             0, 1, 0),
    SETTING(h264_proxy_menu,     0, 1, 0),
    SETTING(sync_beep,           0, 1, 1),
    SETTING(output_format,       0, 5, 3),
    SETTING(rec_border,          0, 1, 1),
    SETTING(tuned_table,         0, 1, 0),
    SETTING(clip_names,          0, 8, 0),
    SETTING(reel_last,           0, 999, 0),
};

static void raw_settings_load(void)
{
    /* (no conversions yet: version 1 is the first numbered one) */
    if (raw_settings_ver < RAW_SETTINGS_VERSION)
        raw_settings_ver = RAW_SETTINGS_VERSION;

    settings_check(raw_settings, COUNT(raw_settings));
}

static unsigned int raw_rec_init()
{
    raw_settings_load();

    {
        extern void (*rec_border_repaint_hook)(void);
        rec_border_repaint_hook = rec_border_repaint;
    }

    if (is_camera("EOSM", "2.0.2"))
    {
        lvfaceEnd  = (void *) 0xFF177FF8;
        aewbSuspend = (void *) 0xFF2606F4;
        CartridgeCancel = (void *) 0xFFA7E7D8;
        more_hacks_are_supported = 1;
        
        /* fixme: these are dummy values (carried over from the 100D) */
        default_width_1080p = 1808;
        default_height_1080p = 726;
        default_width_x5 = 2592;
        default_height_x5 = 1107;
        default_height_720p = 726;
    }
    
    
    cam_eos_m = is_camera("EOSM", "2.0.2");

    /* Hide card spanning (only the 5D3 had two card slots) */
    for (struct menu_entry * e = raw_video_menu[0].children; !MENU_IS_EOL(e); e++)
    {
        if (streq(e->name, "Card Spanning") )
        {
            e->shidden = 1;
            card_spanning = 0; /* Just to make sure */
        }

        /* Slim EOS M RAW video menu */
        if (cam_eos_m && (
            streq(e->name, "Aspect ratio") ||
            streq(e->name, "Pre-record") ||
            streq(e->name, "Rec trigger") ||
            streq(e->name, "Digital dolly") ||
            streq(e->name, "H.264 proxy") ||
            streq(e->name, "Use SRM memory") ||
            streq(e->name, "Show graph") ||
            streq(e->name, "Sync beep") ||
            streq(e->name, "Show EDMAC") ||
            streq(e->name, "Playback") ||
            streq(e->name, "Advanced...")
        ))
            e->shidden = 1;
    }

    if (cam_eos_m)
    {
        use_srm_memory = 1;
        sync_beep = 1;
        film_format_index = 0;  /* the slim menu has no such row: only crop_rec's Film Format applies */
    }
    
    /* Hide More/All hacks options from not supported models  */
    if (!more_hacks_are_supported)
    {
        raw_video_menu[0].children[13].max = 1;
    }
    
    /* Hide All hacks option from not supported models */
    if (more_hacks_are_supported && !CartridgeCancel_works)
    {
        raw_video_menu[0].children[13].max = 2;
    }

    /* EOS M slim: RAW status is shown elsewhere — omit the Movie menu entry. */
    if (!cam_eos_m)
    {
        menu_add("Movie", raw_video_menu, COUNT(raw_video_menu));

        /* hack: force proper alignment in menu */
        raw_video_menu->children->parent_menu->split_pos = 15;
    }
    else
    {
        /* Flat Small Hacks on Settings; Kill Global Draw at the end of Monitoring (V10: it decides
         * whether the monitoring tools stay on screen while recording; was on Movie). */
        if (small_hacks > 2)
            small_hacks = 2;
        menu_add("Settings", slim_small_hacks_menu, COUNT(slim_small_hacks_menu));
        menu_add("Overlay", slim_kill_gd_menu, COUNT(slim_kill_gd_menu));
        menu_add("Settings", slim_rec_border_menu, COUNT(slim_rec_border_menu));
        menu_add("Settings", slim_tuned_table_menu, COUNT(slim_tuned_table_menu));
        menu_add("Settings", slim_clip_names_menu, COUNT(slim_clip_names_menu));
    }

    lvinfo_add_items (info_items, COUNT(info_items));

    /* some cards may like this */
    if (warm_up)
    {
        NotifyBox(100000, "Card warming up...");
        char warmup_filename[100];
        snprintf(warmup_filename, sizeof(warmup_filename), "%s/warmup.raw", get_dcim_dir());
        FILE* f = FIO_CreateFile(warmup_filename);
        if (f)
        {
            FIO_WriteFile(f, (void*)0x40000000, 8*1024*1024 * (1 << warm_up));
            FIO_CloseFile(f);
            FIO_RemoveFile(warmup_filename);
        }
        NotifyBoxHide();
    }
    
    /* allocate queue that other modules will fill with blocks to write to the current file */
    mlv_block_queue = (struct msg_queue *) msg_queue_create("mlv_block_queue", 100);

    lossless_init();

    settings_sem = create_named_semaphore(0, 1);

    ASSERT(((uint32_t)task_create("compress_task", 0x0F, 0x1000, compress_task, (void*)0) & 1) == 0);

    return 0;
}

static unsigned int raw_rec_deinit()
{
    return 0;
}

MODULE_INFO_START()
    MODULE_INIT(raw_rec_init)
    MODULE_DEINIT(raw_rec_deinit)
MODULE_INFO_END()

MODULE_CBRS_START()
    MODULE_CBR(CBR_VSYNC, raw_rec_vsync_cbr, 0)
    MODULE_CBR(CBR_VSYNC_SETPARAM, raw_rec_vsync_setparam_cbr, 0)
    MODULE_CBR(CBR_KEYPRESS_RAW, raw_rec_keypress_cbr_raw, 0)
    MODULE_CBR(CBR_SHOOT_TASK, raw_rec_polling_cbr, 0)
    MODULE_CBR(CBR_DISPLAY_FILTER, raw_rec_update_preview, 0)
    MODULE_NAMED_CBR("snd_rec_enabled", h264_proxy_snd_rec_cbr)
MODULE_CBRS_END()

MODULE_CONFIGS_START()
    MODULE_CONFIG(raw_settings_ver)
    MODULE_CONFIG(raw_video_enabled)
    MODULE_CONFIG(resolution_index_x)
    MODULE_CONFIG(res_x_fine)    
    MODULE_CONFIG(aspect_ratio_index)
    MODULE_CONFIG(film_format_index)
    MODULE_CONFIG(measured_write_speed)
    MODULE_CONFIG(pre_record)
    MODULE_CONFIG(rec_trigger)
    MODULE_CONFIG(card_spanning)
    MODULE_CONFIG(dolly_mode)
    MODULE_CONFIG(preview_mode)
    MODULE_CONFIG(preview_toggle)
    MODULE_CONFIG(use_srm_memory)
    MODULE_CONFIG(small_hacks)
    MODULE_CONFIG(kill_gd)
    MODULE_CONFIG(warm_up)
    MODULE_CONFIG(sync_beep)
    MODULE_CONFIG(output_format)
    MODULE_CONFIG(h264_proxy_menu)
    MODULE_CONFIG(rec_border)
    MODULE_CONFIG(tuned_table)
    MODULE_CONFIG(clip_names)
    MODULE_CONFIG(reel_last)
MODULE_CONFIGS_END()
