/** \file
 * Slim Settings panel — explicit order via placeholders.
 * Module/core entries fill placeholders by name.
 */
#include "dryos.h"
#include "menu.h"
#include "config.h"

#ifdef CONFIG_SLIM_MENUS

/* Order of Settings panel rows. Entries fill these placeholders by name. */
static struct menu_entry custom_menu_placeholders[] =
{
    /* recording */
    /* V10 order (user): controls, screen, shutter, recording, card, Canon's menu last.
     * Hidden (set and forget, still working): Speed Boost, HDMI Output, HDMI Resolution,
     * Card Benchmark, Unlocked Exposure (always on in Slim). */
    { .name = "Main Dial",           .placeholder = 1 },
    { .name = "Up/Down Button",      .placeholder = 1 },
    { .name = "INFO Button",         .placeholder = 1 },
    { .name = "SET Button",          .placeholder = 1 },
    { .name = "Half-Shutter / * Record", .placeholder = 1 },
    { .name = "IR Remote",           .placeholder = 1 },
    /* screen */
    { .name = "Screen Layout",       .placeholder = 1 },
    { .name = "REC Border",          .placeholder = 1 },
    { .name = "HDMI Output",         .placeholder = 1 },
    { .name = "HDMI Resolution",     .placeholder = 1 },
    { .name = "Speed Boost",         .placeholder = 1 },
    /* shutter */
    { .name = "Shutter Range",       .placeholder = 1 },
    { .name = "Shutter Fine-Tune",   .placeholder = 1 },
    { .name = "Unlocked Exposure",   .placeholder = 1 },
    /* recording and card */
    { .name = "Compression",         .placeholder = 1 },
    { .name = "Card Overclock",      .placeholder = 1 },
    { .name = "Card Access Mode",    .placeholder = 1 },
    { .name = "Card Benchmark",      .placeholder = 1 },
    { .name = "Clip Names",          .placeholder = 1 },
    /* last */
    { .name = "Canon EOS Menu",      .placeholder = 1 },
};

#ifdef CONFIG_EOSM
/* IR Remote: a Canon RC-1 / RC-6 type infrared remote reaches ML as the REC button (0x1E), so it
 * already starts and stops recording, but only while Canon's drive mode is "Self-timer: 10sec./
 * remote" (tested with RC-1 and an Amazon Basics remote, REMOTE.LOG 2026-12-17). That setting is
 * hard to reach with FilmGate running, so this row switches it: ON = self-timer/remote, OFF =
 * single shooting. The value shown is read back from Canon's drive mode. */
#include "property.h"
#include "propvalues.h"
#include "lens.h"
static int ir_remote_ui = 0;

/* Left/Right on the row (EM_INLINE_ADJUST, like the other Settings rows) call ir_remote_select
 * directly in the menu task. Not lens_set_drivemode() / run_in_separate_task(): the first waits up
 * to 64 s for "ready to take a picture" (not met in movie mode with the menu open) and the second
 * closes the menu. SET on a plain ON/OFF row only flips .priv and never calls .select, which is why
 * the first two test builds could not toggle (2026-12-17). */
static int ir_remote_asked = -1;        /* drive mode last asked for, -1 = none */
static int ir_remote_asked_at = 0;

static MENU_SELECT_FUNC(ir_remote_select)
{
    int dm = (drive_mode == DRIVE_SELFTIMER_REMOTE) ? DRIVE_SINGLE : DRIVE_SELFTIMER_REMOTE;
    ir_remote_asked = dm;
    ir_remote_asked_at = get_ms_clock();
    prop_request_change(PROP_DRIVE, &dm, 0);     /* 0 = Canon's own length for PROP_DRIVE */
}

static MENU_UPDATE_FUNC(ir_remote_update)
{
    ir_remote_ui = (drive_mode == DRIVE_SELFTIMER_REMOTE);
    MENU_SET_VALUE(ir_remote_ui ? "ON" : "OFF");
    MENU_SET_ENABLED(1);
    if (ir_remote_asked >= 0)
    {
        if (drive_mode == ir_remote_asked)
            ir_remote_asked = -1;
        else if (get_ms_clock() - ir_remote_asked_at > 1500)
            MENU_SET_WARNING(MENU_WARN_ADVICE, "Canon kept drive mode 0x%x (asked for 0x%x).", drive_mode, ir_remote_asked);
    }
}

static struct menu_entry ir_remote_entry[] =
{
    {
        .name       = "IR Remote",
        .priv       = &ir_remote_ui,
        .max        = 1,
        .choices    = CHOICES("OFF", "ON"),
        .select     = ir_remote_select,
        .update     = ir_remote_update,
        .edit_mode  = EM_INLINE_ADJUST,
        .icon_type  = IT_DICE,
        .help       = "ON: a Canon RC-1 / RC-6 type IR remote starts and stops recording.",
        .help2      = "Point it at the front of the camera. While ON, a photo waits Canon's 10 s self-timer.",
    },
};

/* V10: MENU opens the FilmGate menu on the shooting screen; Canon's own menu is here (or MENU
 * pressed twice quickly). */
extern void menu_request_canon_menu(void);

static MENU_SELECT_FUNC(canon_menu_select)
{
    menu_request_canon_menu();
}

static struct menu_entry canon_menu_entry[] =
{
    {
        .name       = "Canon EOS Menu",
        .select     = canon_menu_select,
        .icon_type  = IT_ACTION,
        .help       = "Open Canon's own menu (sound, AF, card format, date ...).",
        .help2      = "Shortcut: press MENU twice quickly on the shooting screen.",
    },
};
#endif

static void custom_menu_init(void)
{
    menu_add("Settings", custom_menu_placeholders, COUNT(custom_menu_placeholders));
#ifdef CONFIG_EOSM
    menu_add("Settings", ir_remote_entry, COUNT(ir_remote_entry));
    menu_add("Settings", canon_menu_entry, COUNT(canon_menu_entry));
#endif
}

INIT_FUNC(__FILE__, custom_menu_init);

#endif /* CONFIG_SLIM_MENUS */
