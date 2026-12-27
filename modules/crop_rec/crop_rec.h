/* crop_rec interface */
extern WEAK_FUNC(ret_0) int analog_gain_is_acive();
extern WEAK_FUNC(ret_0) int crop_rec_is_enabled();
extern WEAK_FUNC(ret_0) int is_LCD_Output();
extern WEAK_FUNC(ret_0) int is_480p_Output();
extern WEAK_FUNC(ret_0) int is_1080i_Full_Output();
extern WEAK_FUNC(ret_0) int is_1080i_Info_Output();
/* Core Live View touch editor interface.  control: 0=crop/mode+resolution,
 * 1=frame rate, 2=bit depth. */
extern WEAK_FUNC(ret_0) int crop_rec_touch_adjust(int control, int delta);
extern WEAK_FUNC(ret_0) int crop_rec_touch_get_value(int control, int slot,
                                                      char *value, int size,
                                                      int *enabled);
/* Custom page Movie controls: 0=Mode, 1=Aspect Ratio, 2=Preset. */
extern WEAK_FUNC(ret_0) int crop_rec_custom_adjust(int control, int delta);
/* Film Format / Frame chosen in the Movie menu: 0 = none, otherwise an index
 * 1..FILM_FRAME_COUNT-1 into the film_frames[] table in src/film-formats.h. */
extern WEAK_FUNC(ret_0) int crop_rec_film_format();
/* The frame to draw: as crop_rec_film_format(), and also CROP MOOD 1x3 (which records the whole
 * readout, so is not a window for mlv_lite). */
extern WEAK_FUNC(ret_0) int crop_rec_film_display_format();
/* V10: how far crop_rec moved the LCD / HDMI 1080i picture to centre the frame on the screen, in the
 * 720 x 480 layer's px (film_screen_nudges); 0 when it did not. */
extern WEAK_FUNC(ret_0) int crop_rec_screen_nudge(int * x, int * y);
/* One line of Live View diagnostics for ML/LOGS/LVRECOV.LOG; returns a signature that changes
 * when the state does. */
extern WEAK_FUNC(ret_0) int crop_rec_lv_transition_diag(char * buffer, int size);
/* Canon's real Live View zoom (1, 5, 10); 0 = not known */
extern WEAK_FUNC(ret_0) int crop_rec_lv_real_zoom(void);
/* 1 when the active recording format is a FILM standard one (A35 ... 8mm): the shutter is shown
 * as an angle first.  0 for VIDEO, CROP MOOD and every other mode. */
extern WEAK_FUNC(ret_0) int crop_rec_film_standard();
/* 1 when the active recording format is a VIDEO standard one (2/3" ... 1/4"): ISO is shown as Gain. */
extern WEAK_FUNC(ret_0) int crop_rec_video_standard();
/* One line for the bottom bar of the Movie menu: the sampling of the selected frame and whether
 * the picture needs a stretch in post.  Returns 0 (buf untouched) when there is nothing to say. */
extern WEAK_FUNC(ret_0) int crop_rec_menu_footer(char * buf, int size);
/* Settings -> Half-Shutter Record: 1 = a half-press of the shutter button starts/stops recording. */
extern WEAK_FUNC(ret_0) int crop_rec_shutter_record();
