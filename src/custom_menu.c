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
    menu_add("Settings", canon_menu_entry, COUNT(canon_menu_entry));
#endif
}

INIT_FUNC(__FILE__, custom_menu_init);

#endif /* CONFIG_SLIM_MENUS */
