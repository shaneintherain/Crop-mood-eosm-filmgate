/**
 * MagicLantern GuiMainTask override
 * This was previously camera-specific
 **/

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

#include <gui.h>

#include <dryos.h>
#include <property.h>
#include <bmp.h>
#include "propvalues.h"
#include "menu.h"
#include <config.h>
#include <consts.h>
#include <lens.h>
#include <config-defines.h>
#include <boot-hack.h>
#include <menu.h>

/**
 * Supported cameras [E] Means it's enabled
 * [E] 1100D: counter_0x0c <-> msg_queue_0x30
 * [E] 600D : counter_0x0c <-> msg_queue_0x30
 * [E] 60D  : counter_0x0c <-> msg_queue_0x30
 * [E] 650D : counter_0x0c <-> msg_queue_0x30
 * [E] EOSM : counter_0x0c <-> msg_queue_0x30
 * [E] 700D : counter_0x0c <-> msg_queue_0x30
 * [E] 100D : counter_0x0c <-> msg_queue_0x30
 * [E] 5D3  : counter_0x0c <-> msg_queue_0x30
 * [E] 6D   : counter_0x0c <-> msg_queue_0x30
 */

/**
 * Easy to support cameras
 * [E] 550D : counter_0x04 <-> msg_queue_0x38
 * [D] 7D   : counter_0x04 <-> msg_queue_0x38
 */

/**
 * Unsupported cameras for now
 * 5D2  : counter_0x04 <-> msg_queue_0x34
 * 50D  : counter_0x04 <-> msg_queue_0x34
 * 500D : counter_0x04 <-> msg_queue_0x34
 */

struct semaphore * gui_sem;

#ifdef GMT_GUICMD_PRESS_BUTTON_SOMETHING
/* V10 (EOS M): a turn of the main dial reaches ML only as a bare GMT_GUICMD_PRESS_BUTTON_SOMETHING
 * (0x54), with no button code after it (key log: 6 clicks = 6 x 0x54, nothing else); Canon then
 * changes the shutter itself.  Every real button is 0x54 followed at once by its own code.  The time of
 * the last bare 0x54 lets the EOS M shutter lock (movtweaks.c) keep a shutter set with the dial instead
 * of putting the old one back.  (The Right button is a bare 0x54 too; it does not change the shutter.) */
static volatile int gui_bare_button_ms = 0;
int gui_dial_turned_recently(int ms)
{
    int t = gui_bare_button_ms;
    return t && get_ms_clock() - t < ms;
}
static void gui_note_button(struct event * event)
{
    if (event->type != 0 || event->param < 0 || event->param == GMT_OLC_INFO_CHANGED)
        return;
    gui_bare_button_ms = (event->param == GMT_GUICMD_PRESS_BUTTON_SOMETHING) ? get_ms_clock() : 0;

#ifdef CONFIG_KILL_FLICKER
    /* V10: while Canon handles a button (Up / Down aperture, the dial, the * button), its GUI state
     * leaves "idle" for a moment; the 10 Hz kill-flicker step (powersave.c) read that as "Canon is
     * showing a screen of its own" and switched Canon's overlay layer back on: its x5 box and
     * arrows, "[9640]" and the * icon showed for a frame, then the step cleared the screen and
     * redrew ML's bars, which went missing for another frame (Atomos capture, V10).  Keep Canon's
     * layer off for a moment after each button in movie Live View, as after closing a menu. */
    extern int kill_canon_gui_mode;
    extern int get_global_draw_setting();
    extern void idle_kill_flicker_hold(int ms);
    if (kill_canon_gui_mode == 1 && lv && is_movie_mode() && !gui_menu_shown() &&
        lv_disp_mode == 0 && lv_dispsize != 10 && !RECORDING && (get_global_draw_setting() & 1))
        idle_kill_flicker_hold(700);
#endif
}
#else
int gui_dial_turned_recently(int ms) { return 0; }
#endif

// return 0 if you want to block this event
static int handle_buttons(struct event * event)
{
    ASSERT(event->type == 0)

    if (event->type != 0) return 1; // only handle events with type=0 (buttons)
    if (handle_common_events_startup(event) == 0) return 0;
    extern int ml_started;
    if (!ml_started) return 1;

    /* ML start-up screen still up: ignore MENU (Canon's menu would open under it) */
    extern int boot_logo_is_active(void);
    if (event->param == BGMT_MENU && boot_logo_is_active()) return 0;

    if (handle_common_events_by_feature(event) == 0) return 0;

    return 1;
}

struct gui_main_struct {
  void *          obj;        // off_0x00;
  uint32_t        counter_550d;
  uint32_t        off_0x08;
  uint32_t        counter; // off_0x0c;
  uint32_t        off_0x10;
  uint32_t        off_0x14;
  uint32_t        off_0x18;
  uint32_t        off_0x1c;
  uint32_t        off_0x20;
  uint32_t        off_0x24;
  uint32_t        off_0x28;
  uint32_t        off_0x2c;
  struct msg_queue *    msg_queue;    // off_0x30;
  struct msg_queue *    off_0x34;    // off_0x34;
  struct msg_queue *    msg_queue_550d;    // off_0x38;
  uint32_t        off_0x3c;
};

extern struct gui_main_struct gui_main_struct;

void ml_gui_main_task()
{
    struct event * event = NULL;
    int index = 0;
    void* funcs[GMT_NFUNCS];
    memcpy(funcs, (void*)GMT_FUNCTABLE, 4*GMT_NFUNCS);
    
    gui_init_end(); // no params?
    
    while(1)
    {
        msg_queue_receive(gui_main_struct.msg_queue, &event, 0);
        gui_main_struct.counter--;

        if (event == NULL) {
            continue;
        }

        index = event->type;

        if (!magic_is_off())
        {

            if (event->type == 0)
            {
#ifdef GMT_GUICMD_PRESS_BUTTON_SOMETHING
                gui_note_button(event);
#endif
                if (handle_buttons(event) == 0) { // ML button/event handler
                    continue;
                }
            }
            else
            {
                if (handle_other_events(event) == 0) {
                    continue;
                }
            }
        }

        if (IS_FAKE(event)) {
           event->arg = 0;      /* do not pass the "fake" flag to Canon code */
        }

        if (event->type == 0 && event->param < 0) {
            continue;           /* do not pass internal ML events to Canon code */
        }

        if ((index >= GMT_NFUNCS) || (index < 0)) {
            continue;
        }

        void(*f)(struct event *) = funcs[index];
        f(event);
    }
} 

TASK_OVERRIDE( gui_main_task, ml_gui_main_task);
