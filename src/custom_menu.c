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
    { .name = "Half-Shutter Record", .placeholder = 1 },
    /* display */
    { .name = "Screen Layout",       .placeholder = 1 },
    { .name = "HDMI Output",         .placeholder = 1 },
    { .name = "HDMI Resolution",     .placeholder = 1 },
    { .name = "REC Border",          .placeholder = 1 },
    /* exposure, set once */
    { .name = "Shutter Range",       .placeholder = 1 },
    { .name = "Shutter Tuning",      .placeholder = 1 },
    { .name = "Expo Override",       .placeholder = 1 },
    /* other */
    { .name = "Small Hacks",         .placeholder = 1 },
    { .name = "More Hacks",          .placeholder = 1 },
    /* files and card */
    { .name = "Clip Names",          .placeholder = 1 },
    { .name = "Card Benchmark",      .placeholder = 1 },
    { .name = "SD Overclock",        .placeholder = 1 },
    { .name = "SD Access Mode",      .placeholder = 1 },
};

static void custom_menu_init(void)
{
    menu_add("Settings", custom_menu_placeholders, COUNT(custom_menu_placeholders));
}

INIT_FUNC(__FILE__, custom_menu_init);

#endif /* CONFIG_SLIM_MENUS */
