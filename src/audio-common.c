#include "dryos.h"
#include "lvinfo.h"
#include "module.h"
#include "raw.h"
#include "zebra.h"
#include "ml-cbr.h"
#include "fps.h"
#include "ltc-decode.h"
#ifdef CONFIG_SLIM_MENUS
#include "menu-grid.h"
#endif

int sound_recording_enabled_canon()
{
    /* 1 means disabled */
    return (sound_recording_mode != 1);
}

/* TODO: may need check for conditions like raw modules loaded and so on */
int sound_recording_enabled()
{
    uint32_t status = 0;
    
    /* ask using ml-cbr */
    ml_notify_cbr("snd_rec_enabled", &status);
    
    if(status)
    {
        return 1;
    }
    
    if (fps_should_record_wav())
    {
        /* this is supposed to work with sound turned off from Canon menu */
        return 1;
    }
    
    if (is_movie_mode() && raw_lv_is_enabled())
    {
        /* no sound option found for raw video */
        return 0;
    }
    
    /* only H.264 is left => check the setting from Canon menu */
    return sound_recording_enabled_canon();
}


void audio_configure(int force);
static void volume_display();
#ifdef FEATURE_HEADPHONE_MONITORING
static void audio_monitoring_update();
#endif
static void audio_monitoring_display_headphones_connected_or_not();
static void audio_menus_init();
static void audio_input_toggle( void * priv, int delta );

static inline unsigned mgain_index2gain(int index);
static inline unsigned mgain_index2bits(int index);
static inline uint8_t audio_gain_to_cmd(int gain);

// Dump the audio registers to a file if defined
#undef CONFIG_AUDIO_REG_LOG
// Or on the scren
#undef CONFIG_AUDIO_REG_BMP

struct gain_struct
{
    struct semaphore *      sem;
    unsigned                alc1;
    unsigned                sig1;
    unsigned                sig2;
};

static struct gain_struct gain = {
    .sem                    = (void*) 1,
};


static CONFIG_VAR_CHANGE_FUNC(lovl_on_change)
{
#ifdef FEATURE_HEADPHONE_OUTPUT_VOLUME
    *(var->value) = COERCE(new_value, 0, 3);
    audio_monitoring_update();
    return 1;
#else
    return 0;
#endif
}

static CONFIG_VAR_CHANGE_FUNC(audio_monitoring_var_on_change)
{
#ifdef FEATURE_HEADPHONE_MONITORING
    *(var->value) = new_value;
    audio_monitoring_update();
    return 1;
#else
    return 0;
#endif
}

static CONFIG_VAR_CHANGE_FUNC(enable_filters_on_change)
{
#ifdef FEATURE_WIND_FILTER
    *(var->value) = new_value;
    audio_configure( 1 );
    return 1;
#else
    return 0;
#endif
}

static CONFIG_INT_EX("audio.lovl",         lovl,             0, lovl_on_change );
static CONFIG_INT_EX("audio.alc-enable",   alc_enable,       0, alc_enable_on_change );
static int loopback = 1;
static CONFIG_INT_EX("audio.input-choice", input_choice,     4, input_choice_on_change ); //0=internal; 1=L int, R ext; 2 = stereo ext; 3 = L int, R ext balanced, 4 = auto (0 or 1)
static CONFIG_INT_EX("audio.filters",      enable_filters,   0, enable_filters_on_change ); //disable the HPF, LPF and pre-emphasis filters
#define cfg_draw_meters 1
static CONFIG_INT_EX("audio.monitoring",   audio_monitoring, 1, audio_monitoring_var_on_change );
static int do_draw_meters = 0;

static struct audio_level audio_levels[2];

struct audio_level *get_audio_levels(void)
{
    return audio_levels;
}

/* ------------------------------------------------------------------------------------
 * Timecode input (SMPTE LTC recorded on one audio channel, e.g. from a Deity TC-1)
 *
 * "Timecode In" (Audio menu): 0 = camera mics (normal meters), 1 = timecode on the left
 * channel, 2 = timecode on the right channel.  In timecode mode the meters in the top bar
 * are replaced by the timecode read from the audio: while recording from what the recorder
 * (mlv_snd) captures; in standby (V10) from a small capture of our own, the standby
 * listener, which stops before the recorder starts its own and starts again after the take
 * (audio_tc_listen_pause / _resume, called by mlv_snd).  Without Live View (or with the
 * listener off) the top bar shows "TC", or the last take's end (dimmed) after a take.
 *
 *   cream  = level fine         orange = peak near full scale (held for 1 s)
 *   blue   = level very low     red    = no valid timecode for 1 s (standby or recording)
 *   yellow = the timecode's own frame rate is not the camera's (e.g. 25 on a 23.976 camera)
 * ------------------------------------------------------------------------------------ */
static CONFIG_INT("audio.tc.input", audio_tc_input, 0);

#define AUDIO_TC_HOT_DB     (-2)    /* peak at or above this (dB) = hot */
#define AUDIO_TC_LOW_DB     (-30)   /* peak at or below this (dB) = too low */
#define AUDIO_TC_HOT_HOLD   1000    /* ms the hot colour stays after a peak */
#define AUDIO_TC_GRACE      1000    /* ms after REC starts before "no timecode" turns red */

static ltc_t tc_dec;
static int tc_dec_ready = 0;
static int tc_last_feed_ms = -100000;
static int tc_hot_until = 0;
static int tc_rec_start_ms = 0;
static int tc_was_recording = 0;

/* last valid timecode of the previous take, shown dimmed in standby until the next REC */
static volatile int tc_last_valid = 0;
static volatile int tc_last_h, tc_last_m, tc_last_s, tc_last_f;

/* standby listener state (the listener itself is further down) */
static volatile int tc_listening = 0;       /* capturing in standby now */
static volatile int tc_listen_since = 0;    /* ms: when it started */
static int tc_fps_warned = 0;               /* the mismatch last warned about (tc x 100000 + camera) */
static volatile int tc_mismatch = 0;        /* a mismatch held for 3 s (yellow) */

/* the camera's rate as a timecode rate x 100 (2398, 2400, 2500, 2997, 3000), or 0 when there is
 * none (18, 48, ...) */
static int audio_tc_camera_x100(void)
{
    int f = fps_get_current_x1000();
    if (f > 23900 && f < 23988) return 2398;
    if (f >= 23988 && f < 24100) return 2400;
    if (f > 24900 && f < 25100) return 2500;
    if (f > 29900 && f < 29985) return 2997;
    if (f >= 29985 && f < 30100) return 3000;
    return 0;
}

/* 1 when the timecode's rate is known well enough to differ from the camera's: 25 against
 * 23.976 at once; 23.976 against 24 (and 29.97 against 30) only once measured (ltc_rate_x100) */
static int audio_tc_rate_differs(const ltc_t * t, int cam)
{
    if (!cam || !t->fps_seen) return 0;
    int tc = ltc_rate_x100(t);
    if (tc) return tc != cam;
    return t->fps_seen != (cam + 50) / 100;     /* 24 / 30 frame timecode not measured yet */
}

/* "23.98", "24", "29.97": a rate x 100 as on a slate */
static void audio_tc_rate_text(char * buf, int size, int x100)
{
    if (x100 % 100) snprintf(buf, size, "%d.%02d", x100 / 100, x100 % 100);
    else            snprintf(buf, size, "%d", x100 / 100);
}

/* called by mlv_snd for every audio buffer it records (a task, not an interrupt), and by the
 * standby listener */
void audio_tc_feed(const int16_t * data, int bytes, int channels, int rate)
{
    if (!audio_tc_input || !data || channels < 1 || channels > 2 || rate < 8000)
        return;

    int now = get_ms_clock();

    /* start fresh for every take (feeding stops between takes) */
    if (!tc_dec_ready || tc_dec.rate != rate || (now - tc_last_feed_ms) > 1500)
    {
        ltc_init(&tc_dec, rate, fps_get_current_x1000());
        tc_dec_ready = 1;
    }
    tc_last_feed_ms = now;

    int ch = audio_tc_input - 1;
    if (ch >= channels) ch = 0;
    ltc_feed(&tc_dec, data + ch, bytes / (2 * channels), channels);

    /* remember the freshest valid timecode (for the standby readout after the take) */
    if (ltc_recent(&tc_dec, 1000))
    {
        tc_last_h = tc_dec.h; tc_last_m = tc_dec.m; tc_last_s = tc_dec.s; tc_last_f = tc_dec.f;
        tc_last_valid = 1;
    }
}

/* text and colour for the top bar; returns the colour */
static int audio_tc_text(char * buf, int size)
{
    int now = get_ms_clock();
    int ch = (audio_tc_input == 2) ? 1 : 0;
    int db = audio_level_to_db(audio_levels[ch].peak_fast);

    if (db >= AUDIO_TC_HOT_DB)
        tc_hot_until = now + AUDIO_TC_HOT_HOLD;
    int level_color =
        (now < tc_hot_until)    ? 19 /* orange (palette 19) */ :
        (db <= AUDIO_TC_LOW_DB) ? COLOR_PEN_SKY :
                                  COLOR_CREAM;

    int rec = RECORDING;
    if (rec && !tc_was_recording)
    {
        tc_rec_start_ms = now;
        tc_last_valid = 0;      /* new take: forget the previous one */
    }
    tc_was_recording = rec;

    if (!rec && tc_listening)
    {
        /* standby, listening: the live timecode, as while recording */
        ltc_t t = tc_dec;
        if (tc_dec_ready && (now - tc_last_feed_ms) < 1000 && ltc_recent(&t, 1000))
        {
            snprintf(buf, size, "%02d:%02d:%02d:%02d", t.h, t.m, t.s, t.f);
            if (level_color != COLOR_CREAM) return level_color;
            return tc_mismatch ? COLOR_YELLOW : COLOR_CREAM;
        }
        snprintf(buf, size, (now - tc_listen_since) < AUDIO_TC_GRACE ? "TC" : "--:--:--:--");
        return (now - tc_listen_since) < AUDIO_TC_GRACE ? level_color : COLOR_RED;
    }

    if (!rec)
    {
        if (tc_last_valid)
        {
            /* standby after a take: where the last clip ended, dimmed so it reads as "old".
             * Level warnings (orange / blue) still take priority. */
            snprintf(buf, size, "%02d:%02d:%02d:%02d", tc_last_h, tc_last_m, tc_last_s, tc_last_f);
            return (level_color == COLOR_CREAM) ? COLOR_PEN_MUTED : level_color;
        }
        snprintf(buf, size, "TC");
        return level_color;
    }

    ltc_t t = tc_dec;   /* snapshot: the recorder updates it from another task */
    if (tc_dec_ready && (now - tc_last_feed_ms) < 1000 && ltc_recent(&t, 1000))
    {
        snprintf(buf, size, "%02d:%02d:%02d:%02d", t.h, t.m, t.s, t.f);
        if (level_color != COLOR_CREAM) return level_color;
        return tc_mismatch ? COLOR_YELLOW : COLOR_CREAM;
    }

    snprintf(buf, size, "--:--:--:--");
    return (now - tc_rec_start_ms) < AUDIO_TC_GRACE ? COLOR_CREAM : COLOR_RED;
}

/* "Sound Recording" (mlv_snd) must be on for timecode to be recorded.
 * If the entry can't be found, assume it is on rather than disabling the feature. */
static int audio_sound_recording_on(void)
{
    int v = menu_get_value_from_script("Movie", "Sound Recording");
    return v != 0;
}

/* timecode mode is active only if selected and sound recording is on */
static int audio_tc_mode(void)
{
    return audio_tc_input && audio_sound_recording_on();
}

/* ---- standby listener (V10): timecode before REC ----
 *
 * While timecode mode is on, in movie mode with Live View running and raw video on, and not
 * recording, capture the audio input as the recorder does (48 kHz, 16 bit stereo, mlv_snd's
 * set-up) into three 50 ms buffers and feed it to the timecode decoder.  The camera has one
 * audio input: mlv_snd calls audio_tc_listen_pause() before it starts capturing for a take
 * (it waits until the listener has stopped) and audio_tc_listen_resume() after its own
 * capture has stopped.  Stopping: the callback stops queueing buffers, and once the
 * capture has run out (two callbacks) StopASIFDMAADC(), as mlv_snd stops.  If no buffer
 * arrives for 0.6 s while listening (something else took the input: a beep, Canon), the
 * listener stops and starts again. */
extern int StartASIFDMAADC(void *, uint32_t, void *, uint32_t, void (*)(), uint32_t);
extern int SetNextASIFADCBuffer(void *, uint32_t);
extern int StopASIFDMAADC();
extern void PowerMicAmp(uint32_t);
extern void SetSamplingRate(int sample_rate, int unknown);
extern int beep_playing;

#define TC_LISTEN_RATE      48000
#define TC_LISTEN_BYTES     (TC_LISTEN_RATE * 2 * 2 / 20)  /* 50 ms of 16-bit stereo: 9600 */
#define TC_LISTEN_BUFS      3

static int16_t * tc_buf[TC_LISTEN_BUFS];
static volatile uint32_t tc_cbr_count = 0;      /* buffers completed since the start */
static volatile int tc_cbr_ms = 0;              /* when the last one completed */
static volatile int tc_stop_req = 0;            /* 1: stop queueing; 2, 3: callbacks since */
static volatile int tc_paused = 0;              /* mlv_snd has (or is about to have) the input */
static volatile int tc_dma_on = 0;              /* our capture is running */
static int tc_fed = 0;                          /* buffers fed to the decoder */

/* ASIF callback (interrupt): buffer tc_cbr_count % 3 is full, the next one is filling: queue
 * the one after it (fed to the decoder by the task in the meantime: two buffer times) */
static void tc_listen_cbr()
{
    if (tc_stop_req)
    {
        if (tc_stop_req < 3) tc_stop_req++;
        return;
    }
    tc_cbr_count++;
    tc_cbr_ms = get_ms_clock();
    SetNextASIFADCBuffer(tc_buf[(tc_cbr_count + 1) % TC_LISTEN_BUFS], TC_LISTEN_BYTES);
}

static void tc_listen_start(void)
{
    if (tc_dma_on) return;
    for (int i = 0; i < TC_LISTEN_BUFS; i++)
        if (!tc_buf[i] && !(tc_buf[i] = fio_malloc(TC_LISTEN_BYTES)))
            return;

    /* as mlv_snd_prepare_audio() and mlv_snd_cbr_started() */
    SoundDevActiveIn(0);
    PowerMicAmp(0);
    SetSamplingRate(TC_LISTEN_RATE, 0);
    MEM(0xC092011C) = 6;            /* 16 bit stereo */
    audio_configure(1);

    tc_stop_req = 0;
    tc_cbr_count = 0;
    tc_fed = 0;
    tc_cbr_ms = get_ms_clock();
    tc_dec_ready = 0;               /* the decoder starts fresh */
    tc_mismatch = 0;
    tc_dma_on = 1;
    StartASIFDMAADC(tc_buf[0], TC_LISTEN_BYTES, tc_buf[1], TC_LISTEN_BYTES, tc_listen_cbr, 0);
    tc_listen_since = get_ms_clock();
    tc_listening = 1;
}

static void tc_listen_stop(void)
{
    if (!tc_dma_on) return;
    tc_listening = 0;
    tc_stop_req = 1;
    /* let the queued buffers run out (2 x 50 ms), as mlv_snd does before StopASIFDMAADC */
    for (int i = 0; i < 30 && tc_stop_req < 3; i++)
        msleep(10);
    StopASIFDMAADC();
    audio_configure(1);
    tc_dma_on = 0;
    tc_dec_ready = 0;
}

/* feed the buffers completed since the last call (task) */
static void tc_listen_feed(void)
{
    uint32_t done = tc_cbr_count;
    if (done - tc_fed > TC_LISTEN_BUFS - 1)
        tc_fed = done - (TC_LISTEN_BUFS - 1);   /* fell behind: skip what may be refilled */
    while (tc_fed != (int)done)
    {
        const int16_t * b = (const int16_t *) UNCACHEABLE(tc_buf[tc_fed % TC_LISTEN_BUFS]);
        audio_tc_feed(b, TC_LISTEN_BYTES, 2, TC_LISTEN_RATE);
        tc_fed++;
    }
}

static int tc_listen_wanted(void)
{
    return !ml_shutdown_requested && audio_tc_mode() && lv && !LV_PAUSED && is_movie_mode() && raw_lv_is_enabled()
        && NOT_RECORDING && !tc_paused && !beep_playing;
}

/* the frame rate warning, once per rate seen */
/* the frame rate check: a mismatch must hold for 3 s, with the same camera and timecode rates
 * all along (the camera's rate is briefly something else while Live View starts or a mode
 * changes: the first test build warned then), before it turns the timecode yellow and is
 * shown once */
static void tc_listen_check_rate(void)
{
    static int key = 0, since = 0;
    /* x10 zoom (SET): Canon runs the preview at 29.97 there, not the recording rate: no check, and
     * the 3 s start again after it (the first timecode build warned in x10) */
    if (lv_dispsize != 1)
    {
        key = 0;
        return;
    }
    ltc_t t = tc_dec;
    if (!tc_dec_ready || !ltc_recent(&t, 1000))
        return;
    int cam = audio_tc_camera_x100();
    int tc = ltc_rate_x100(&t);
    int now = get_ms_clock();
    if (!audio_tc_rate_differs(&t, cam))
    {
        key = 0;
        if (tc && cam) { tc_mismatch = 0; tc_fps_warned = 0; }  /* matches: warn again if it changes */
        return;
    }
    int k = (tc ? tc : t.fps_seen * 100) * 100000 + cam;
    if (k != key) { key = k; since = now; return; }
    if (now - since < 3000) return;
    tc_mismatch = 1;
    if (tc_fps_warned == k) return;
    tc_fps_warned = k;
    char a[8], b[8];
    if (tc) audio_tc_rate_text(a, sizeof(a), tc);
    else    snprintf(a, sizeof(a), "%d", t.fps_seen);
    audio_tc_rate_text(b, sizeof(b), cam);
    NotifyBox(4000, "Timecode is %s fps, camera %s fps", a, b);
}

static struct semaphore * tc_sem = NULL;     /* start / stop / pause one at a time */
static int tc_paused_ms = 0;

/* V10: the listener runs inside audio_common_task (no task of its own).  EOS M 2.0.2 has a fixed
 * number of DryOS task slots (104) and nearly all are taken at idle: a permanent task of ours could
 * leave raw_rec_task without one, and then REC does nothing (found by Crop Mor3, 5D3 / EOS M:
 * github.com/ozcancelik/crop_mor3).  Called every MIN_MSLEEP; works every 40 ms while capturing,
 * every 200 ms otherwise. */
static int tc_next_ms = 0;

static void tc_listen_step(void)
{
    if (!tc_sem) return;
    int now = get_ms_clock();
    /* not in the first 2 s after power-on (was 10 s; the start-up problem it was meant for was the
     * capture running into the shutdown, fixed there) */
    if (now < 2000 || now < tc_next_ms) return;
    tc_next_ms = now + (tc_dma_on ? 40 : 200);

    /* a pause that no take followed (recording did not start): give up after 5 s */
    if (tc_paused && NOT_RECORDING && now - tc_paused_ms > 5000)
        tc_paused = 0;

    /* every path below must reach give_semaphore: REC waits for it (audio_tc_listen_pause) */
    take_semaphore(tc_sem, 0);
    if (tc_listen_wanted())
    {
        if (!tc_dma_on)
        {
            tc_listen_start();
        }
        else
        {
            tc_listen_feed();
            tc_listen_check_rate();
            /* nothing for 0.6 s: something else took the input; start again */
            if (get_ms_clock() - tc_cbr_ms > 600)
                tc_listen_stop();
        }
    }
    else if (tc_dma_on)
    {
        tc_listen_stop();
    }
    give_semaphore(tc_sem);
}

/* power-off (audio_common_task's TASK_LOOP ends): never leave the capture running into Canon's shutdown */
static void tc_listen_shutdown(void)
{
    if (!tc_sem) return;
    take_semaphore(tc_sem, 1000);
    tc_paused = 1;
    tc_listen_stop();
    give_semaphore(tc_sem);
}

/* mlv_snd: before its own capture starts.  Returns once the listener has stopped (~0.1 s). */
void audio_tc_listen_pause(void)
{
    tc_paused_ms = get_ms_clock();
    tc_paused = 1;
    if (!tc_sem) return;            /* the task has not started: nothing to stop */
    /* never hold up REC for long: after 1 s, stop the listener without the lock */
    int locked = (take_semaphore(tc_sem, 1000) == 0);
    tc_listen_stop();
    if (locked) give_semaphore(tc_sem);
}

/* mlv_snd: its own capture has stopped */
void audio_tc_listen_resume(void)
{
    tc_paused = 0;
}

// from linux snd_soc_update_bits()
static void masked_audio_ic_write(
                           unsigned reg,     // the register we wish to manipulate (eg AUDIO_IC_SIG1)
                           unsigned mask, // the range of bits we want to manipulate (eg 0x05 or b0000111) to only allow changes to b3,b2,b0
                           unsigned bits     // the bits we wish to set (eg 0x02 or b000010 to set b1, while clearing others within scope of the mask)
                           )
{
    unsigned old,new;                       // variable to store current register value
    old = audio_ic_read(reg-0x100);  // read current register value
    new = (old &~mask) | (bits & mask);
    _audio_ic_write(reg | new);    // bitwise OR everything together and call _audio_ic_write function
}


/** Returns a dB translated from the raw level
 *
 * Range is -40 to 0 dB
 */
int
audio_level_to_db(
                  int                   raw_level
                  )
{
    int db;
    
    for( db = 40 ; db ; db-- )
        {
            if( audio_thresholds[db] > raw_level )
                return -db;
        }
    
    return 0;
}

#ifdef OSCOPE_METERS
void draw_meters(void)
{
#define MAX_SAMPLES 720
    static int16_t levels[ MAX_SAMPLES ];
    static uint32_t index;
    levels[ index++ ] = audio_read_level();
    
    if( index >= MAX_SAMPLES )
        index = 0;
    
    
    struct vram_info * vram = &vram_info[ vram_get_number(2) ];
    //thunk audio_dev_compute_average_level = (void*) 0xFF9725C4;
    //audio_dev_compute_average_level();
    
    // The level goes from -40 to 0
    uint32_t x;
    for( x=0 ; x<MAX_SAMPLES && x<vram->width ; x++ )
        {
            uint16_t y = 256 + levels[ x ] / 128;
            vram->vram[ y * vram->pitch + x ] = 0xFFFF;
        }
    
    uint32_t y;
    for( y=0 ; y<128 ; y++ )
        {
            vram->vram[ y * vram->pitch + index ] = 0x888F;
        }
    
}
#else

static char left_label[10] = "LEFT ";
static char right_label[10] = "RIGHT";

static uint8_t __attribute__((unused))
db_to_color(
            int                 db
            )
{
    /* Film Edge: greys, red only when close to clipping */
    if( db < -25 )
        return COLOR_GRAY(45);
    if( db < -12 )
        return COLOR_GRAY(70);
    if( db < -3 )
        return COLOR_WHITE;
    return COLOR_RED;
}

static uint8_t __attribute__((unused))
db_peak_to_color(
                 int                    db
                 )
{
    if( db < -3 )
        return COLOR_WHITE;
    return COLOR_RED;
}


static void
draw_meter(
           int          x_origin,
           int          y_origin,
           int          meter_height,
           struct       audio_level *   level,
           char *       label,
           unsigned int width
           )
{
    if( !bmp_vram() )
        return;
    
    const int32_t db_peak_fast = audio_level_to_db( level->peak_fast );
    const int32_t db_peak = audio_level_to_db( level->peak );
    
    // levels go from -40 to 0
    /* Solid bar: white, amber from -12 dB, red from -3 dB, on a dark grey track.
     * Every pixel is drawn exactly once per refresh (no clearing first), so it does not flicker.
     * No peak-hold marker: the bar simply follows the level. */
    const int bar_x0 = x_origin + AUDIO_METER_LABEL_W;
    const int w = (int) width;
    const int fast = COERCE((int32_t)w + db_peak_fast * (int32_t)w / 40, 0, w);
    const int amber_x = w - 12 * w / 40;
    const int red_x = w - 3 * w / 40;
    const int edges[5] = { 0, amber_x, red_x, w, w };
    static const uint8_t lit_color[3] = { COLOR_WHITE, 19, COLOR_RED };
    for (int band = 0; band < 3; band++)
    {
        int x0 = edges[band], x1 = edges[band + 1];
        int xl = COERCE(fast, x0, x1);          /* lit part of this band */
        /* refined look: a thin (4 px) bar in the middle of the meter's row; the rest of the row
         * is filled with the bar background, so every pixel is still drawn once per refresh */
        const int bh = MIN(4, (int) meter_height - 2);
        const int by = y_origin + ((int) meter_height - bh) / 2;
        bmp_fill(COLOR_BLACK, bar_x0 + x0, y_origin + 1, x1 - x0, by - (y_origin + 1));
        bmp_fill(COLOR_BLACK, bar_x0 + x0, by + bh, x1 - x0, y_origin + (int) meter_height - 1 - (by + bh));
        if (xl > x0)
            bmp_fill(lit_color[band], bar_x0 + x0, by, xl - x0, bh);
        if (x1 > xl)
            bmp_fill(UI_PILL, bar_x0 + xl, by, x1 - xl, bh);
    }

    /* refined look: only the channel letter (L / R) in grey; no input name, no dB value */
    (void) db_peak;
    /* no "%c" here: the camera's printf does not handle it (it filled the whole bar with the letter) */
    char letter[4] = { label[0], ' ', ' ', 0 };
    bmp_printf( FONT(FONT_SMALL, UI_UNIT, COLOR_BLACK), x_origin, y_origin, "%s", letter );
}


__attribute__((unused)) static void
draw_ticks(
   int x_origin,
   int y_origin,
   int tick_height,
   int width
)
{
    const int pitch = BMPPITCH;
    uint16_t * row = (uint16_t*) bmp_vram();

    if( !row )
        return;

    row += (pitch/2) * y_origin + AUDIO_METER_OFFSET*2 + x_origin/2;
    
    const uint16_t white_word = 0
        | ( COLOR_PEN_MUTED <<  8 )
        | ( COLOR_PEN_MUTED <<  0 );
    
    for( ; tick_height > 0 ; tick_height--, row += pitch/2 )
    {
        for(int db = -40; db <= 0 ; db += 5 )
        {
            const uint32_t x_db = width + db * width / 40;
            row[x_db/2-1] = white_word;
            row[x_db/2] = white_word;
        }
    }
}

static int audio_cmd_to_gain_x1000(int cmd);

/* these will be set by the LV info bar manager */
static int audio_meter_x = INT_MIN;
static int audio_meter_y = INT_MIN;
static int audio_meter_width = INT_MIN;

static int audio_meters_are_drawn_common()
{
#ifdef FEATURE_AUDIO_METERS
    if (!sound_recording_enabled())
        return 0;
        
    if (gui_menu_shown())
    {
#ifdef CONFIG_SLIM_MENUS
        if (menu_grid_is_active())
            return 0;
#endif
        return is_menu_active("Audio");
    }
    else
    {
        return is_movie_mode() && do_draw_meters && zebra_should_run() && !get_halfshutter_pressed();
    }
#else
    return 0;
#endif
}

/* font of the audio item in the top bar (set by audio_meter_update) */
static uint32_t audio_meter_font = FONT(FONT_MED_LARGE, COLOR_CREAM, COLOR_BLACK);

/* timecode mode: draw the timecode (or the "TC" label) instead of the meters */
static void draw_timecode(int x0, int y0, int width)
{
    char text[16];
    int color = audio_tc_text(text, sizeof(text));
    /* the top bar font is centre-aligned: force left alignment so the text starts at x0 */
    uint32_t font = FONT(audio_meter_font, color, FONT_BG(audio_meter_font));
    font = (font & ~(FONT_ALIGN_MASK | FONT_TEXT_WIDTH_MASK)) | FONT_ALIGN_LEFT;
    int w = bmp_string_width(font, "00:00:00:00") + 6;
    if (width > 0 && w > width) w = width;
    bmp_fill(FONT_BG(font), x0, y0, w, fontspec_height(font));
    bmp_printf(font, x0, y0, "%s", text);
}

/* Normal VU meter */
static void draw_meters(void)
{
    // The db values are multiplied by 8 to make them
    // smoother.
    int x0 = audio_meter_x;
    int y0 = audio_meter_y;
    int width = audio_meter_width;

    if (menu_active_and_not_hidden()) /* not managed by LV info bars; show the meters in the help bar */
    {
        x0 = 0;
        y0 = 457;
        width = 640;    /* can be full-screen */
    }
    
    if (x0 == INT_MIN || y0 == INT_MIN || width == INT_MIN)
    {
        /* don't know yet where to draw */
        return;
    }

    /* While the top bar is being laid out again (e.g. when recording starts), the position
     * can briefly be off the left edge.  On HDMI that area is visible and never cleared, so a
     * frozen copy of the meters stayed there.  Only draw inside the screen. */
    if (x0 < 0 || x0 + width > 720)
        return;

    /* The bar has moved (LCD -> HDMI while starting up): the meters drawn at the old place stayed there as
     * a second, frozen pair (photo 2026-12-27).  Put back what belongs under them first. */
    if (!menu_active_and_not_hidden() && lv && is_movie_mode())
    {
        static int old_x = INT_MIN, old_y = INT_MIN, old_w = 0;
        extern int film_canvas_restore_area(int x, int y, int w, int h);
        extern int film_canvas_ready(void);
        if (old_y != INT_MIN && old_y != y0)
        {
            if (film_canvas_ready() == 0)
                return;     /* the frame is just being placed: try again next time */
            film_canvas_restore_area(old_x, old_y - 2, old_w + AUDIO_METER_LABEL_W + 2, 36);
            lens_display_set_dirty();
        }
        old_x = x0; old_y = y0; old_w = width;
    }

    if (audio_tc_mode())
    {
        draw_timecode(x0, y0, width);
        return;
    }

    /* refined look: two thin bars, no tick marks between them */
    draw_meter( x0, y0 + 0, 10, &audio_levels[0], left_label, width);
    draw_meter( x0, y0 + 12, 10, &audio_levels[1], right_label, width);

        if (gui_menu_shown() && alc_enable)
        {
            int dgain_x1000 = audio_cmd_to_gain_x1000(audio_ic_read(AUDIO_IC_ALCVOL));
            bmp_printf(FONT_MED, 10, 410, "AGC:%s%d.%03d dB", dgain_x1000 < 0 ? "-" : " ", ABS(dgain_x1000) / 1000, ABS(dgain_x1000) % 1000);
        }
}

static LVINFO_UPDATE_FUNC(audio_meter_update)
{
    /* this is more like a placeholder; it's used to integrate the meters in the top bar, without conflicting with other elements,
     * but for quick refreshes we have a different task that redraws just the meters, not the entire bar */
    if (audio_meters_are_drawn())
    {
        /* if it's alone, draw it big; if not, draw it smaller */
        int is_big = fontspec_width(item->fontspec) >= fontspec_width(FONT_MED_LARGE);
        int label_width = AUDIO_METER_LABEL_W;
        item->width = MIN((is_big ? 720 : 360) / 40 * 40, 720-item->x);
        audio_meter_font = item->fontspec;
        if (audio_tc_mode())
        {
            /* timecode mode: only as wide as the timecode, so the other items keep their room */
            item->width = bmp_string_width(item->fontspec, "00:00:00:00") + 6;
            label_width = 0;
        }

        audio_meter_x = item->x - item->width/2;
        audio_meter_y = item->y;
        audio_meter_width = item->width - label_width;
        item->custom_drawing = 1;
        
        if (can_draw)
        {
            /* could be a little cleaner, but should do the job as long as draw_meters is thread-safe */
            draw_meters();
        }
    }
}

static struct lvinfo_item info_items[] = {
    {
        .name = "Audio meters",
        .which_bar = LV_TOP_BAR_ONLY,
        .update = audio_meter_update,
        .preferred_position = -128,
        .priority = 2,
    },
};

static void audio_meter_init()
{
    lvinfo_add_item(info_items);
}

INIT_FUNC("audio.meter.init", audio_meter_init);

#endif

static int
audio_cmd_to_gain_x1000(
                        int                     cmd
                        )
{
    int gain_x1000 = (cmd - 145) * 375;
    return gain_x1000;
}




static void
compute_audio_levels(
                     int ch
                     )
{
    struct audio_level * const level = &audio_levels[ch];
    
    int raw = audio_read_level( ch );
    if( raw < 0 )
        raw = -raw;
    
    level->last     = raw;
    level->avg      = (level->avg * 15 + raw) / 16;
    if( raw > level->peak )
        level->peak = raw;
    
    if( raw > level->peak_fast )
        level->peak_fast = raw;
    
    // Decay the peak to the average
    level->peak = ( level->peak * 63 + level->avg ) / 64;
    level->peak_fast = ( level->peak_fast * 7 + level->avg ) / 8;
}

/** Task to monitor the audio levels.
 *
 * Compute the average and peak level, periodically calling
 * the draw_meters() function to display the results on screen.
 * \todo Check that we have live-view enabled and the TFT is on
 * before drawing.
 */
/* V10: no meters while the screen is held black during a Live View restart (crop_rec's black
 * cover after a format change, the black hand-over after a menu closes): the meter task drew
 * them alone on the black screen for a few frames (Atomos capture).  crop_rec renews the hold
 * every 10 ms while its cover is up; it runs out 200 ms after the cover is gone. */
static volatile int audio_meters_hold_until = 0;
void audio_meters_hold(int ms)
{
    audio_meters_hold_until = get_ms_clock() + ms;
}
static int audio_meters_held(void)
{
    extern volatile int film_canvas_handoff;
    extern int overlay_black_held(void);    /* V10: nor on the black as a menu closes */
    return film_canvas_handoff || overlay_black_held() || (int)(get_ms_clock() - audio_meters_hold_until) < 0;
}

static int audio_meters_step( int reconfig_audio )
{

    if(audio_meters_are_drawn())
    {
        if(!is_mvr_buffer_almost_full() && !audio_meters_held())
        {
            BMP_LOCK( draw_meters(); );
        }

        if(RECORDING)
        {
            reconfig_audio = 0;
        }
        else if(!reconfig_audio)
        {
#if defined(CONFIG_EOSM)
            void PowerMicAmp();
            PowerMicAmp(0);
            #endif
            reconfig_audio = 1;
        }
    }
    else if(PLAY_OR_QR_MODE || MENU_MODE)
    {
        reconfig_audio = 0;
    }

    if(audio_monitoring)
    {
        static int hp = 0;
        int h = AUDIO_MONITORING_HEADPHONES_CONNECTED;

        if (h != hp)
        {
            audio_monitoring_display_headphones_connected_or_not();
        }
        hp = h;
    }

    return reconfig_audio;
}

static void audio_common_task(void * unused)
{
    /* Reset audio levels */
    audio_levels[0].peak = audio_levels[1].peak = 0;
    audio_levels[0].avg = audio_levels[1].avg = 0;

    /* some models require the audio to be enabled using audio_configure() */
#if defined(CONFIG_EOSM)
    int reconfig_audio = 0; // Needed to turn on Audio IC at boot, maybe need for 100D
#else
    int reconfig_audio = 1;
    #endif

    int meters_slept_times = 0;

    tc_sem = create_named_semaphore("tc_listen", 1);    /* V10 standby timecode listener */

    TASK_LOOP
    {
        msleep(MIN_MSLEEP);
        /* Preserve level sampling accuracy, but draw meters less often while
         * recording so their bitmap updates consume less display bandwidth. */
        int meter_refresh_ms = RECORDING ? 100 : 50;
        int meters_sleep_cycles = DISPLAY_IS_ON ?
            (meter_refresh_ms / MIN_MSLEEP) : (500 / MIN_MSLEEP);
        meters_slept_times++;
        compute_audio_levels(0);
        compute_audio_levels(1);
        if(meters_slept_times >= meters_sleep_cycles) {
            reconfig_audio = audio_meters_step(reconfig_audio);
            meters_slept_times = 0;
        }
        tc_listen_step();
    }

    tc_listen_shutdown();
}

TASK_CREATE( "audio_common_task", audio_common_task , 0, 0x18, 0x1000 );
/** Write the MGAIN2-0 bits.
 * Table 19 for the gain values (variable "bits"):
 *
 *   0 == +0 dB
 *   1 == +20 dB
 *   2 == +26 dB
 *   3 == +32 dB
 *   4 == +10 dB
 *   5 == +17 dB
 *   6 == +23 dB
 *   7 == +29 dB
 *
 * Why is it split between two registers?  I don't know.
 
 
 ==================================
 * 500d mono chip gain settings - by: coutts
 
 0 == +0 dB
 1 == +20 dB
 2 == +26 dB
 3 == +32 dB
 4 == +10 dB
 5 == +17 dB
 6 == +23 dB
 7 == +29 dB
 8 == +3 dB
 9 == +6 dB
*/


#if defined(CONFIG_AUDIO_REG_LOG) || defined(CONFIG_AUDIO_REG_BMP)

// Do not write the value; just read them and record to a logfile
static uint16_t audio_regs[] = {
    AUDIO_IC_PM1,
    AUDIO_IC_PM2,
    AUDIO_IC_SIG1,
    AUDIO_IC_SIG2,
    AUDIO_IC_ALC1,
    AUDIO_IC_ALC2,
    AUDIO_IC_IVL,
    AUDIO_IC_IVR,
    AUDIO_IC_OVL,
    AUDIO_IC_OVR,
    AUDIO_IC_ALCVOL,
    AUDIO_IC_MODE3,
    AUDIO_IC_MODE4,
    AUDIO_IC_PM3,
    AUDIO_IC_FIL1,
    AUDIO_IC_HPF0,
    AUDIO_IC_HPF1,
    AUDIO_IC_HPF2,
    AUDIO_IC_HPF3,
    AUDIO_IC_LPF0,
    AUDIO_IC_LPF1,
    AUDIO_IC_LPF2,
    AUDIO_IC_LPF3,
};

static const char * audio_reg_names[] = {
    "AUDIO_IC_PM1",
    "AUDIO_IC_PM2",
    "AUDIO_IC_SIG1",
    "AUDIO_IC_SIG2",
    "AUDIO_IC_ALC1",
    "AUDIO_IC_ALC2",
    "AUDIO_IC_IVL",
    "AUDIO_IC_IVR",
    "AUDIO_IC_OVL",
    "AUDIO_IC_OVR",
    "AUDIO_IC_ALCVOL",
    "AUDIO_IC_MODE3",
    "AUDIO_IC_MODE4",
    "AUDIO_IC_PM3",
    "AUDIO_IC_FIL1",
    "AUDIO_IC_HPF0",
    "AUDIO_IC_HPF1",
    "AUDIO_IC_HPF2",
    "AUDIO_IC_HPF3",
    "AUDIO_IC_LPF0",
    "AUDIO_IC_LPF1",
    "AUDIO_IC_LPF2",
    "AUDIO_IC_LPF3",
};

static FILE * reg_file;

static void
audio_reg_dump( int force )
{
    if( !reg_file )
        return;
    
    static uint16_t last_regs[ COUNT(audio_regs) ];
    
    unsigned i;
    int output = 0;
    for( i=0 ; i<COUNT(audio_regs) ; i++ )
        {
            const uint16_t reg = audio_ic_read( audio_regs[i] );
        
            if( reg != last_regs[i] || force )
                {
                    my_fprintf(
                               reg_file,
                               "%s %02x\n",
                               audio_reg_names[i],
                               reg
                               );
                    output = 1;
                }
        
            last_regs[i] = reg;
        }
    
    if( output )
        my_fprintf( reg_file, "%s\n", "" );
}


static void
audio_reg_close( void )
{
    if( reg_file )
        FIO_CloseFile( reg_file );
    reg_file = NULL;
}


static void
audio_reg_dump_screen()
{
    int i, x, y;
    for( i=0 ; i<COUNT(audio_regs) ; i++ )
        {
            const uint16_t reg = audio_ic_read( audio_regs[i] );
            x = 10 + (i / 30) * 200;
            y = 50 + (i % 30) * 12;
            bmp_printf(FONT_SMALL, x, y,
                       "%s %02x\n",
                       audio_reg_names[i],
                       reg
                       );
        }
}

#endif



int mic_inserted = -1;
PROP_HANDLER( PROP_MIC_INSERTED )
{
    if (mic_inserted != -1)
        {
            NotifyBox(2000,
                      "Microphone %s", 
                      buf[0] ? 
                      "connected" :
                      "disconnected");
        }
    
    mic_inserted = buf[0];
    
    audio_configure( 1 );
}

static int get_input_source()
{
    int input_source;
    //setup input_source based on choice and mic pluggedinedness
    if (input_choice == 4) {
        input_source = mic_inserted ? 2 : 0;
    } else {
        input_source = input_choice;
    }
    return input_source;
}

static void
audio_set_meterlabel(){

	int input_source = get_input_source();
    
    //those char*'s cause a memory corruption, don't know why
    //char * left_labels[] =  {"L INT", "L INT", "L EXT", "L INT"}; //these are used by draw_meters()
    //char * right_labels[] = {"R INT", "R EXT", "R EXT", "R BAL"}; //but defined and set here, because a change to the pm3 array should be changed in them too.
    switch (input_source)
        {
        case 0:
            snprintf(left_label,  sizeof(left_label),  "L INT");
            snprintf(right_label, sizeof(right_label), "R INT");
            break;
        case 1:
            snprintf(left_label,  sizeof(left_label),  "L INT");
            snprintf(right_label, sizeof(right_label), "R EXT");
            break;
        case 2:
            snprintf(left_label,  sizeof(left_label),  "L EXT");
            snprintf(right_label, sizeof(right_label), "R EXT");
            break;
        case 3:
            snprintf(left_label,  sizeof(left_label),  "L INT");
            snprintf(right_label, sizeof(right_label), "R BAL");
            break;
        }

}

#if 0
static void
audio_o2gain_display( void * priv, int x, int y, int selected )
{
    static uint8_t gains[] = { 0, 6, 12, 18 };
    unsigned gain_reg= *(unsigned*) priv;
    gain_reg &= 0x3;
    
    bmp_printf(
               selected ? MENU_FONT_SEL : MENU_FONT,
               x, y,
               //23456789
               "o2gain:  -%2d dB",
               gains[ gain_reg ]
               );
}
#endif


static const char* get_audio_input_string()
{
    switch(input_choice) {
        case 0:
            return "Internal mic";
        case 1:
            return "L:int R:ext";
        case 2:
            return "External Stereo";
        case 3:
            return "L:int R:balanced";
        case 4:
            return (mic_inserted? "Auto int/EXT" : "Auto INT/ext");
        default:
            break;
    }
    return "error";
}


static void audio_monitoring_force_display(int x)
{
    #ifdef HOTPLUG_VIDEO_OUT_PROP_DELIVER_ADDR
    prop_deliver(*(uint32_t **)(HOTPLUG_VIDEO_OUT_PROP_DELIVER_ADDR), &x, 4, 0x0);
    #endif
}

void audio_monitoring_display_headphones_connected_or_not()
{
    NotifyBox(2000,
              "Headphones %s", 
              AUDIO_MONITORING_HEADPHONES_CONNECTED ? 
              "connected" :
              "disconnected");
}

PROP_INT(PROP_USBRCA_MONITOR, rca_monitor);

#ifdef FEATURE_HEADPHONE_MONITORING

static void
audio_monitoring_toggle( void * priv, int delta )
{
    audio_monitoring = !audio_monitoring;
    audio_monitoring_update(); //call audio_monitoring_force_display()
}
#endif

static void
enable_recording(int mode)
{
    switch( mode )
    {
        case 0:
            // Movie recording stopped;  (fallthrough)
        case 2:
            // Movie recording started
            give_semaphore( gain.sem );
            break;
        case 1:
            // Movie recording about to start? : 600D do not override audio here. Recording start/stop will call case2 and case 2 together. So twice audio_configre() need more cpu/mem overhead. will stop recording.because buffer will full.
            break;
        default:
            // Uh?
            break;
    }
}

// to be called from some other tasks that may mess with audio 
static void audio_force_reconfigure() 
{
    give_semaphore( gain.sem ); 
}

static void
enable_meters(int mode)
{
    loopback = do_draw_meters = !mode;
    audio_configure( 1 );
}



PROP_HANDLER( PROP_LV_ACTION )
{
    const unsigned mode = buf[0];
    enable_meters( mode );
}

PROP_HANDLER( PROP_MVR_REC_START )
{
    const unsigned mode = buf[0];
    enable_recording( mode );
}



void input_toggle()
{
#ifdef FEATURE_INPUT_SOURCE
    set_config_var_ptr(&input_choice, input_choice + 1);
    NotifyBox(2000, "Input: %s", get_audio_input_string());
#endif
}


/* ---- "Timecode In" menu entry (Movie page, under Sound Recording) ---- */

static MENU_UPDATE_FUNC(audio_tc_update)
{
    if (!audio_sound_recording_on())
    {
        /* grey it out: timecode rides on the recorded audio */
        MENU_SET_WARNING(MENU_WARN_NOT_WORKING, "Turn Sound Recording on to use Timecode In.");
        MENU_SET_HELP("Needs Sound Recording ON. Timecode is read from the recorded audio.");
    }
    else if (audio_tc_input)
        MENU_SET_HELP("Top bar: live timecode in standby (Live View) and while recording.");
}

static struct menu_entry audio_tc_menus[] = {
    {
        .name       = "Timecode",
        .priv       = &audio_tc_input,
        .max        = 2,
        .choices    = CHOICES("OFF", "L Channel", "R Channel"),
        .icon_type  = IT_DICE,   /* always enabled: value 0 (OFF) must not grey the row */
        .edit_mode  = EM_INLINE_ADJUST,
        .update     = audio_tc_update,
        .help       = "Timecode on one audio channel (e.g. Deity TC-1). Shows in standby and while recording.",
        .help2      = "Orange = too hot, blue = too low, red = no timecode, yellow = not the camera's fps.",
    },
};

static void audio_tc_init()
{
    /* The slim UI has no Audio tab, so this lives on the Movie page. */
    menu_add("Movie", audio_tc_menus, COUNT(audio_tc_menus));
}

INIT_FUNC("audio.tc.init", audio_tc_init);
