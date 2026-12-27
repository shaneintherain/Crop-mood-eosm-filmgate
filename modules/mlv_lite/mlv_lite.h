/* mlv_lite interface */
extern WEAK_FUNC(ret_0) int which_output_format();
extern WEAK_FUNC(ret_0) int is_more_hacks_selected();
extern WEAK_FUNC(ret_0) int AeWbTask_Disabled();
extern WEAK_FUNC(ret_0) int mlv_raw_rec_busy();
/* EOS M slim: Settings → INFO Button = framing toggles ML framing preview (see crop_rec.c). */
extern WEAK_FUNC(ret_0) void mlv_lite_info_framing_toggle(void);
/* INFO button "Kill Global Draw": toggles the setting, returns the new state (0/1). */
extern WEAK_FUNC(ret_0) void mlv_lite_info_framing_reset(void);
extern WEAK_FUNC(ret_0) void mlv_lite_set_small_hacks_more(void);
/* crop_rec: the recorded size the crop marks were last placed for (0 = none) */
extern WEAK_FUNC(ret_0) int mlv_lite_cropmarks_size(int * w, int * h);
/* crop_rec: the new film frame's picture area straight from the tables (same readout only); 0 = no */
extern WEAK_FUNC(ret_0) int mlv_lite_film_rect_direct(int * x1, int * y1, int * x2, int * y2);
/* V10 record-stop diagnostics: note one step of the stop sequence (a fixed string) with a value,
 * timestamped; written to ML/LOGS/LVRECOV.LOG afterwards, never while recording. */
extern WEAK_FUNC(ret_0) void mlv_lite_stop_event(const char * what, int value);
