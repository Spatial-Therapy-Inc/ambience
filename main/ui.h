// The app's two pages: browse (preview a sound, pick its duration) and playing (the countdown). Everything here runs
// in the LVGL task, except the requests below, which may also come from USB or the side key.
#pragma once

#include <stdbool.h>

#include "lvgl.h"

#ifdef __cplusplus
extern "C" {
#endif

/** Builds the pages on `screen` (the caller holds board_lock()). */
void ui_build(lv_obj_t *screen, bool english);

/** The side key was pressed short (any task): handled by the next tick. */
void ui_side_key_tap(void);
/** USB browse controls, handled by the same LVGL tick. */
void ui_download(void);
void ui_next(void);

/** Leaving for Yay (any task): stops the sound and records how long it played. */
void ui_leave(void);
/** Minutes that played, rounded (0 when nothing did). */
int ui_played_minutes(void);
/** Sounds in firmware and on the card. */
int ui_sound_count(void);

#ifdef __cplusplus
}
#endif
