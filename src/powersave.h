#ifndef _powersave_h_
#define _powersave_h_

/* reset the powersave timer (as if you would press a button) */
void powersave_prolong();

/* disable powersave timer */
void powersave_prohibit();

/* re-enable powersave timer */
void powersave_permit();

/* stop LiveView activity, leave shutter open */
/* the sensor is turned off, and the LV image will freeze */
/* method similar to what Canon code does when entering PLAY mode from LV */
void PauseLiveView();

/* back to LiveView from paused state */
int ResumeLiveView();

/* same, for a pause that began at x5: goes back to x5 as soon as Live View runs, instead of after
 * set_lv_zoom's fixed waits (500 ms before, 150 ms after).  steps (6 values, may be 0): when each step
 * was done, ms from the call: 0 Canon's restart, 1 frames running, 2 x5 confirmed, 3 frames at x5;
 * 4 = 1 when Canon did not confirm x5 and the usual slow way was used; 5 unused. */
int ResumeLiveViewQuick(int * steps);

/* turn display on/off */
void display_on();
void display_off();

/* ML powersave in LV */
int idle_is_powersave_enabled();
int idle_is_powersave_active();
int idle_is_powersave_enabled_on_info_disp_key();

/* internal hooks (to be refactored as CBRs) */
void idle_led_blink_step(int k);
void idle_powersave_step();
int handle_powersave_key(struct event * event);
void idle_kill_flicker();

/* V11: the screen is being kept black on purpose: redraws wait (see powersave.c) */
void overlay_black_hold(int ms);
void overlay_black_release(void);
int overlay_black_held(void);
int film_view_redraw(void);

/* after an ML menu closes in LV: keep Canon's overlay (x5 arrows) off */
void idle_kill_flicker_after_menu();
void idle_kill_flicker_hold(int ms);
#endif
