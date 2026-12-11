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
    /* buttons */
    { .name = "INFO Button",         .placeholder = 1 },
    { .name = "SET Button",          .placeholder = 1 },
    { .name = "Up/Down Button",      .placeholder = 1 },
    { .name = "Left/Right Button",   .placeholder = 1 },
    { .name = "Half-Shutter Record", .placeholder = 1 },
    /* display */
    { .name = "Screen Layout",       .placeholder = 1 },
    { .name = "HDMI Output",         .placeholder = 1 },
    { .name = "HDMI Resolution",     .placeholder = 1 },
    { .name = "REC Border",          .placeholder = 1 },
    /* exposure, set once */
    { .name = "Shutter Range",       .placeholder = 1 },
    { .name = "Shutter Fine-Tune",      .placeholder = 1 },
    { .name = "Unlocked Exposure",       .placeholder = 1 },
    /* other */
    { .name = "Speed Boost",         .placeholder = 1 },
    { .name = "Max Boost",          .placeholder = 1 },
    /* files and card */
    { .name = "Clip Names",          .placeholder = 1 },
    { .name = "Card Benchmark",      .placeholder = 1 },
    { .name = "Card Overclock",        .placeholder = 1 },
    { .name = "SD Access Mode",      .placeholder = 1 },
    /* last */
    { .name = "Canon Menu",          .placeholder = 1 },
};

#ifdef CONFIG_EOSM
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
        .name       = "Canon Menu",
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
    menu_add("Settings", canon_menu_entry, COUNT(canon_menu_entry));
#endif
}

INIT_FUNC(__FILE__, custom_menu_init);

#endif /* CONFIG_SLIM_MENUS */
