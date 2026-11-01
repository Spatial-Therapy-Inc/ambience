// The app's two pages: browse (preview a sound, pick its duration) and playing (the countdown). Everything here runs
// in the LVGL task, except the three calls at the bottom, which are for the side key and the leaving.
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

/** Leaving for Yay (any task): stops the sound and records how long it played. */
void ui_leave(void);
/** Minutes that played, rounded (0 when nothing did). */
int ui_played_minutes(void);
/** Sounds on the card that can be played. */
int ui_sound_count(void);

#ifdef __cplusplus
}
#endif
