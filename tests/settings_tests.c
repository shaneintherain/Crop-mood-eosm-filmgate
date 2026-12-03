/* Tests for the saved-settings code of crop_rec (tests/run.sh pulls the real table and the real
 * functions out of modules/crop_rec/crop_rec.c, and the real range check from src/settings-check.h) */
#include <stdio.h>
#include <string.h>
#include <limits.h>
#include "film-formats.h"
#include "settings-check.h"

#define COUNT(x) ((int)(sizeof(x) / sizeof((x)[0])))
#define COERCE(x, lo, hi) ((x) < (lo) ? (lo) : ((x) > (hi) ? (hi) : (x)))
static int failures = 0, checks = 0;
#define CHECK(cond, ...) do { checks++; if (!(cond)) { failures++; printf("FAIL: " __VA_ARGS__); printf("\n"); } } while (0)

/* the saved variables, same names and defaults as in crop_rec.c */
static int fps_over = 0, tapdisp = 1, crop_preset_fps_reduce = 1, crop_preset_index = 3, shutter_range = 0,
           fix_dual_iso_flicker = 1, bit_depth_analog = 1, brighten_lv_method = 0, crop_preset_ar_menu = 4,
           crop_preset_1x1_res_menu = 3, crop_preset_1x3_res_menu = 1, crop_preset_3x3_res_menu = 2,
           crop_preset_fps_menu = 0, SET_button = 1, Half_Shutter = 2, INFO_button = 6, Shutter_rec = 0,
           Arrows_U_D = 3, more_hacks = 1, Arrows_L_R = 2, crop_settings_ver = 0, slim_film_fmt = 0, slim_film_frames = 0,
           slim_canon = 0, slim_canon_res = 0, slim_canon_fps = 24, slim_canon_mask = 0, slim_canon_opacity = 0;

/* ---- real code from crop_rec.c ---- */
#include "crop_rec_snippets.h"

static void reset_defaults(void)
{
    fps_over = 0; tapdisp = 1; crop_preset_fps_reduce = 1; crop_preset_index = 3; shutter_range = 0;
    fix_dual_iso_flicker = 1; bit_depth_analog = 1; brighten_lv_method = 0; crop_preset_ar_menu = 4;
    crop_preset_1x1_res_menu = 3; crop_preset_1x3_res_menu = 1; crop_preset_3x3_res_menu = 2;
    crop_preset_fps_menu = 0; SET_button = 1; Half_Shutter = 2; INFO_button = 6; Shutter_rec = 0;
    Arrows_U_D = 3; more_hacks = 1; Arrows_L_R = 2; crop_settings_ver = CROP_SETTINGS_VERSION; slim_film_fmt = 0; slim_film_frames = 0;
    slim_canon = 0; slim_canon_res = 0; slim_canon_fps = 24; slim_canon_mask = 0; slim_canon_opacity = 0;
}

int main(void)
{
    /* --- settings_check itself --- */
    {
        int a = 5, b = 50, c = -3;
        struct setting_range t[] = { SETTING(a, 0, 10, 7), SETTING(b, 0, 10, 7), SETTING(c, 0, 10, 7) };
        int n = settings_check(t, 3);
        CHECK(n == 2 && a == 5 && b == 7 && c == 7, "settings_check: n=%d a=%d b=%d c=%d", n, a, b, c);
        a = 0; b = 10;
        CHECK(settings_check(t, 2) == 0, "settings_check: both ends of the range are valid");
        int big = INT_MAX, small = INT_MIN;
        struct setting_range t2[] = { SETTING(big, 0, 10, 1), SETTING(small, 0, 10, 2) };
        settings_check(t2, 2);
        CHECK(big == 1 && small == 2, "settings_check: extreme values are reset");
    }

    /* --- table sanity: every default (and every fix value) is inside its own range --- */
    for (int i = 0; i < COUNT(crop_settings); i++)
    {
        CHECK(crop_settings[i].min <= crop_settings[i].max, "table row %d: min > max", i);
        CHECK(crop_settings[i].fix >= crop_settings[i].min && crop_settings[i].fix <= crop_settings[i].max, "table row %d: reset value outside the range", i);
    }
    reset_defaults();
    {
        int saved_ver = crop_settings_ver;
        CHECK(settings_check(crop_settings, COUNT(crop_settings)) == 0, "the default values must all be inside their ranges");
        CHECK(saved_ver == crop_settings_ver, "range check must not touch the version");
    }

    /* --- fresh install: nothing changes, version becomes current --- */
    reset_defaults();
    crop_settings_load();
    CHECK(crop_settings_ver == CROP_SETTINGS_VERSION, "version after first load: %d", crop_settings_ver);
    CHECK(INFO_button == 6 && Arrows_U_D == 3 && SET_button == 1 && crop_preset_index == 3 && fps_over == 0, "fresh defaults must stay as they are (INFO = Quick Menu)");

    /* --- config from the oldest builds (version 0): INFO and arrows are converted --- */
    static const struct { int old_info, new_info; const char * what; } info_map[] = {
        /* OFF and every choice that became OFF end up as Quick Panel (6): the default since version 5 */
        { 0, 6, "OFF -> Quick Panel" }, { 1, 6, "Aperture -> OFF -> Quick Panel" }, { 2, 6, "False Color -> OFF (removed in V10) -> Quick Panel" }, { 3, 6, "Dual ISO -> OFF -> Quick Panel" }, { 4, 6, "Framing -> OFF -> Quick Panel" },
    };
    for (int i = 0; i < COUNT(info_map); i++)
    {
        reset_defaults(); crop_settings_ver = 0;
        INFO_button = info_map[i].old_info;
        crop_settings_load();
        CHECK(INFO_button == info_map[i].new_info, "v0 INFO %s: %d -> %d, expected %d", info_map[i].what, info_map[i].old_info, INFO_button, info_map[i].new_info);
    }
    /* --- SET: the new monitoring choices stay; the values other cameras used (3-8) -> x10 zoom --- */
    for (int v = 1; v <= 13; v++)
    {
        reset_defaults(); crop_settings_ver = CROP_SETTINGS_VERSION; SET_button = v;
        crop_settings_load();
        int expect = (v >= 3 && v <= 8) ? 1 : v;
        CHECK(SET_button == expect, "SET %d -> %d, expected %d", v, SET_button, expect);
    }

    reset_defaults(); crop_settings_ver = 0; Arrows_U_D = 1; Arrows_L_R = 1;
    crop_settings_load();
    CHECK(Arrows_U_D == 3 && Arrows_L_R == 3, "v0 arrows ISO (1) become 3: %d %d", Arrows_U_D, Arrows_L_R);
    reset_defaults(); crop_settings_ver = 0; Arrows_U_D = 2;
    crop_settings_load();
    CHECK(Arrows_U_D == 2, "v0 arrows Aperture (2) stays 2");

    /* --- version 2 config (Dual ISO still in the list): 1 -> OFF, 2..6 -> 1..5 --- */
    for (int v = 0; v <= 6; v++)
    {
        reset_defaults(); crop_settings_ver = 2; INFO_button = v;
        crop_settings_load();
        int expect = (v <= 1) ? 0 : v - 1;
        if (expect == 5) expect = 0;                 /* old framing: hidden since version 4 */
        if (expect == 3 || expect == 4) expect = 0;  /* Zebras, False Color: removed in V10 */
        if (expect == 0) expect = 6;                 /* OFF: Quick Panel since version 5 */
        CHECK(INFO_button == expect, "v2 INFO %d -> %d, expected %d", v, INFO_button, expect);
    }

    /* --- version 3 config: Framing (5) becomes OFF, everything else stays --- */
    for (int v = 0; v <= 6; v++)
    {
        reset_defaults(); crop_settings_ver = 3; INFO_button = v; Shutter_rec = 1;
        crop_settings_load();
        int expect = (v >= 3 && v <= 5) ? 0 : v;     /* Framing hidden; Zebras, False Color removed in V10 */
        if (expect == 0) expect = 6;                 /* OFF: Quick Panel since version 5 */
        CHECK(INFO_button == expect, "v3 INFO %d -> %d, expected %d", v, INFO_button, expect);
        CHECK(Shutter_rec == 1, "v3 Half-Shutter Record must stay on");
    }

    /* --- version 4 config (no INFO default yet): OFF becomes Quick Panel once, other choices stay --- */
    for (int v = 0; v <= 6; v++)
    {
        reset_defaults(); crop_settings_ver = 4; INFO_button = v;
        crop_settings_load();
        int expect = (v >= 3 && v <= 5) ? 6 : (v == 0 ? 6 : v);   /* Zebras (3), False Color (4) removed in V10 */
        CHECK(INFO_button == expect, "v4 INFO %d -> %d, expected %d", v, INFO_button, expect);
        CHECK(crop_settings_ver == CROP_SETTINGS_VERSION, "v4 config must be raised to the current version");
    }

    /* --- current config: INFO choices on the list stay; OFF and the removed ones (V10: INFO can no
     * longer be OFF) become Quick Menu; loading twice changes nothing more --- */
    for (int v = 0; v <= 11; v++)
    {
        reset_defaults(); crop_settings_ver = CROP_SETTINGS_VERSION; INFO_button = v; Shutter_rec = 1;
        crop_settings_load();
        int expect = (v == 1 || v == 2 || v == 6 || v == 9 || v == 10 || v == 11) ? v : 6;
        CHECK(INFO_button == expect, "v%d INFO %d -> %d, expected %d", CROP_SETTINGS_VERSION, v, INFO_button, expect);
        CHECK(Shutter_rec == 1, "current Half-Shutter Record must stay on");
        int after = INFO_button;
        crop_settings_load();
        CHECK(INFO_button == after && crop_settings_ver == CROP_SETTINGS_VERSION, "second load must change nothing");
    }
    reset_defaults(); crop_settings_ver = 0; INFO_button = 2;   /* old FC, converted once... */
    crop_settings_load();
    int once = INFO_button;
    crop_settings_load();                            /* ...and not again */
    CHECK(INFO_button == once, "converted INFO value must not be converted twice");

    /* --- a config written by a NEWER build is not converted and the version is not lowered --- */
    reset_defaults(); crop_settings_ver = CROP_SETTINGS_VERSION + 4; INFO_button = 1;
    crop_settings_load();
    CHECK(crop_settings_ver == CROP_SETTINGS_VERSION + 4 && INFO_button == 1, "newer config: version %d INFO %d", crop_settings_ver, INFO_button);

    /* --- damaged / hand-edited values are reset --- */
    reset_defaults(); crop_settings_ver = 3;
    crop_preset_index = 9; crop_preset_1x1_res_menu = 99; crop_preset_3x3_res_menu = -4; crop_preset_ar_menu = 5;
    crop_preset_fps_menu = 12; bit_depth_analog = -2; fps_over = 2000000000; SET_button = 0; Arrows_U_D = 7;
    INFO_button = 40; slim_film_fmt = FILM_FORMAT_COUNT; slim_film_frames = -1; shutter_range = 2; tapdisp = 6;
    crop_settings_load();
    CHECK(crop_preset_index == 1, "crop_preset_index reset to 1, got %d", crop_preset_index);
    CHECK(crop_preset_1x1_res_menu == 3 && crop_preset_3x3_res_menu == 2 && crop_preset_ar_menu == 4 && crop_preset_fps_menu == 0, "preset menus reset to defaults");
    CHECK(bit_depth_analog == 1 && fps_over == 0 && SET_button == 1 && Arrows_U_D == 3 && INFO_button == 6, "other values reset (INFO back to Quick Menu)");
    CHECK(slim_film_fmt == 0 && slim_film_frames == 0 && shutter_range == 0 && tapdisp == 1, "film format / misc reset");

    /* --- legitimate values from every menu survive --- */
    reset_defaults(); crop_settings_ver = 3;
    crop_preset_index = 2; crop_preset_1x1_res_menu = 7; crop_preset_1x3_res_menu = 3; crop_preset_3x3_res_menu = 0;
    crop_preset_ar_menu = 0; crop_preset_fps_menu = 3; bit_depth_analog = 3; fps_over = -100000; SET_button = 2;
    Arrows_U_D = 0; INFO_button = 6; slim_film_fmt = 11; slim_film_frames = 0xFFFFFF; tapdisp = 5;
    crop_settings_load();
    CHECK(crop_preset_index == 2 && crop_preset_1x1_res_menu == 7 && crop_preset_1x3_res_menu == 3 && crop_preset_3x3_res_menu == 0 &&
          crop_preset_ar_menu == 0 && crop_preset_fps_menu == 3 && bit_depth_analog == 3 && fps_over == -100000 && SET_button == 2 &&
          Arrows_U_D == 0 && INFO_button == 6 && slim_film_fmt == 11 && slim_film_frames == 0xFFFFFF && tapdisp == 5,
          "values at the edge of their ranges must be kept");

    /* --- Frame choice per Film Format (2 bits each, saved in one number) --- */
    reset_defaults();
    for (int f = 0; f < FILM_FORMAT_COUNT; f++)
        for (int k = 0; k < film_formats[f].count; k++)
        {
            slim_film_frames = 0;
            slim_film_frame_set(f, k);
            CHECK(slim_film_frame_get(f) == k, "frame %d of format %d reads back as %d", k, f, slim_film_frame_get(f));
            for (int o = 0; o < FILM_FORMAT_COUNT; o++)
                if (o != f)
                    CHECK(slim_film_frame_get(o) == 0, "setting format %d changed format %d", f, o);
        }
    slim_film_frames = 0;
    for (int f = 0; f < FILM_FORMAT_COUNT; f++)
        slim_film_frame_set(f, film_formats[f].count - 1);
    for (int f = 0; f < FILM_FORMAT_COUNT; f++)
        CHECK(slim_film_frame_get(f) == film_formats[f].count - 1, "all formats at their last frame: format %d reads %d", f, slim_film_frame_get(f));
    slim_film_frames = (1 << (2 * FILM_FORMAT_COUNT)) - 1;                        /* every field = 3: must clamp to the last valid frame */
    for (int f = 0; f < FILM_FORMAT_COUNT; f++)
        CHECK(slim_film_frame_get(f) == film_formats[f].count - 1, "format %d: stored 3 must clamp to %d, got %d", f, film_formats[f].count - 1, slim_film_frame_get(f));
    CHECK(slim_film_frames <= (1 << (2 * FILM_FORMAT_COUNT)) - 1, "frames field fits its range");

    /* --- S16 / 16mm / 1" saved on the full-width 1x3 readout by an older build -> 1x3 Narrow --- */
    for (int f = 0; f < FILM_FORMAT_COUNT; f++)
    {
        reset_defaults();
        crop_preset_index = 2; crop_preset_1x3_res_menu = 0; crop_preset_ar_menu = 3; slim_film_fmt = f;
        crop_settings_load();
        int expect = (!film_is_cm(f) && film_format_has_readout(f, FILM_RO_1X3N)) ? 4 :
                     (!film_is_cm(f) && film_format_has_readout(f, FILM_RO_1X3S)) ? 5 : 0;
        CHECK(crop_preset_1x3_res_menu == expect, "format %d on old 1x3 Highest 2.35:1: preset %d, expected %d", f, crop_preset_1x3_res_menu, expect);
        crop_settings_load();
        CHECK(crop_preset_1x3_res_menu == expect, "format %d: second load must change nothing", f);
    }
    reset_defaults();
    crop_preset_index = 2; crop_preset_1x3_res_menu = 1; crop_preset_ar_menu = 3; slim_film_fmt = 2;
    crop_settings_load();
    CHECK(crop_preset_1x3_res_menu == 1, "1x3 Higher is left alone");
    reset_defaults();
    crop_preset_index = 2; crop_preset_1x3_res_menu = 4; crop_preset_ar_menu = 3; slim_film_fmt = 6;
    crop_settings_load();
    CHECK(crop_preset_1x3_res_menu == 4, "1x3 Narrow (4) is a valid saved value (1\" Actual)");
    /* V10: 16mm Actual saved on 1x3 Narrow -> 1x3 Short (it stays 16mm); S16 on it stays */
    reset_defaults();
    crop_preset_index = 2; crop_preset_1x3_res_menu = 4; crop_preset_ar_menu = 3; slim_film_fmt = 3;
    crop_settings_load();
    CHECK(crop_preset_1x3_res_menu == 5, "16mm on 1x3 Narrow -> 1x3 Short (5), got %d", crop_preset_1x3_res_menu);
    crop_settings_load();
    CHECK(crop_preset_1x3_res_menu == 5, "1x3 Short (5) is a valid saved value");
    /* 16mm 2.35:1 saved on 1440p -> Wide (14); 16mm 16:9 stays on 1440p (3) */
    reset_defaults();
    crop_preset_index = 1; crop_preset_1x1_res_menu = 3; slim_film_fmt = 3; slim_film_frames = 3 << (2 * 3);
    crop_settings_load();
    CHECK(crop_preset_1x1_res_menu == 14, "16mm 2.35:1 on 1440p -> Wide, got %d", crop_preset_1x1_res_menu);
    reset_defaults();
    crop_preset_index = 1; crop_preset_1x1_res_menu = 3; slim_film_fmt = 3; slim_film_frames = 1 << (2 * 3);
    crop_settings_load();
    CHECK(crop_preset_1x1_res_menu == 3, "16mm 16:9 stays on 1440p, got %d", crop_preset_1x1_res_menu);
    /* S16 2.35:1 saved on 2.8K -> Tall (15) */
    reset_defaults();
    crop_preset_index = 1; crop_preset_1x1_res_menu = 1; slim_film_fmt = 2; slim_film_frames = 3 << (2 * 2);
    crop_settings_load();
    CHECK(crop_preset_1x1_res_menu == 15, "S16 2.35:1 on 2.8K -> Tall, got %d", crop_preset_1x1_res_menu);
    /* 1/2" 16:9 saved on Narrow -> Medium (12); 1/2" 4:3 stays on Narrow (8) */
    reset_defaults();
    crop_preset_index = 1; crop_preset_1x1_res_menu = 8; slim_film_fmt = 8; slim_film_frames = 0;
    crop_settings_load();
    CHECK(crop_preset_1x1_res_menu == 12, "1/2\" 16:9 on Narrow -> Medium, got %d", crop_preset_1x1_res_menu);
    reset_defaults();
    crop_preset_index = 1; crop_preset_1x1_res_menu = 8; slim_film_fmt = 8; slim_film_frames = 1 << (2 * 8);
    crop_settings_load();
    CHECK(crop_preset_1x1_res_menu == 8, "1/2\" 4:3 stays on Narrow, got %d", crop_preset_1x1_res_menu);
    /* 1": its saved Frame decides (Actual stays on 1x3 Narrow, 16:9 goes to 1x3 Short) */
    reset_defaults();
    crop_preset_index = 2; crop_preset_1x3_res_menu = 4; crop_preset_ar_menu = 3; slim_film_fmt = 6;
    slim_film_frames = 0;
    crop_settings_load();
    CHECK(crop_preset_1x3_res_menu == 4, "1\" Actual stays on 1x3 Narrow, got %d", crop_preset_1x3_res_menu);
    reset_defaults();
    crop_preset_index = 2; crop_preset_1x3_res_menu = 4; crop_preset_ar_menu = 3; slim_film_fmt = 6;
    slim_film_frames = 1 << (2 * 6);
    crop_settings_load();
    CHECK(crop_preset_1x3_res_menu == 5, "1\" 16:9 on 1x3 Narrow -> 1x3 Short, got %d", crop_preset_1x3_res_menu);
    reset_defaults();
    crop_preset_index = 2; crop_preset_1x3_res_menu = 4; crop_preset_ar_menu = 3; slim_film_fmt = 2;
    slim_film_frames = 2 << (2 * 2);
    crop_settings_load();
    CHECK(crop_preset_1x3_res_menu == 5, "S16 1.85:1 on 1x3 Narrow -> 1x3 Short, got %d", crop_preset_1x3_res_menu);

    printf("settings_tests: %d checks, %d failed\n", checks, failures);
    return failures != 0;
}
