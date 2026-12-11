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

/* TEST (V10 key log): every button event Canon's GUI task receives, and what ML did with it, is
 * written to ML/LOGS/KEYS.LOG (first 600 events after power-on; flushed from movtweak_step).
 * Remove after the test. */
#include "lens.h"
#include "fio-ml.h"
#include "propvalues.h"
#include "menu.h"
#define KEYLOG_N 600
static struct { int t, type, param, arg, res, disp, mode, menu; } keylog[KEYLOG_N];
static volatile int keylog_count = 0;
static int keylog_flushed = 0;
static void keylog_add(struct event * e, int res)
{
    if (keylog_count >= KEYLOG_N) return;
    if (e->type != 0 || e->param == GMT_OLC_INFO_CHANGED || e->param < 0) return;   /* buttons only (v2) */
    if (!lv || gui_menu_shown()) return;     /* Live View presses only */
    int i = keylog_count;
    keylog[i].t = get_ms_clock(); keylog[i].type = e->type; keylog[i].param = e->param; keylog[i].arg = e->arg;
    keylog[i].res = res; keylog[i].disp = lv_dispsize; keylog[i].mode = lv_disp_mode; keylog[i].menu = gui_menu_shown();
    keylog_count = i + 1;
}
void keylog_flush(void)
{
    int n = keylog_count;
    if (n <= keylog_flushed || RECORDING) return;   /* never write while recording */
    FILE * f = FIO_CreateFileOrAppend("ML/LOGS/KEYS.LOG");
    if (!f) return;
    for (int i = keylog_flushed; i < n; i++)
        my_fprintf(f, "%d ms  type %d  param 0x%x  arg 0x%x  ML %s  x%d disp %d menu %d\n",
                   keylog[i].t, keylog[i].type, keylog[i].param, keylog[i].arg,
                   keylog[i].res ? "passed" : "TOOK", keylog[i].disp, keylog[i].mode, keylog[i].menu);
    FIO_CloseFile(f);
    keylog_flushed = n;
}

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
                int r = handle_buttons(event);
                keylog_add(event, r);
                if (r == 0) { // ML button/event handler
                    continue;
                }
            }
            else
            {
                int r = handle_other_events(event);
                keylog_add(event, r);
                if (r == 0) {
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
