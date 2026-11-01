// Ambience's plain-C rules (host tested): the durations the dial offers, the countdown, the dial's step and the
// sound to go to on a swipe.
#pragma once

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define AMB_DURATION_COUNT 9    // the dial's steps
#define AMB_DURATION_DEFAULT 4  // the step of 30 minutes

/** The minutes of step `index` (0..AMB_DURATION_COUNT-1): 5, 10, 15, 20, 30, 45, 60, 90, 120. */
int amb_duration_minutes(int index);

#define AMB_DIAL_DEG_PER_STEP 30.0f  // turning the rim this far moves the dial one step

/** The dial moves as the finger turns: from `from_deg` to `to_deg` (degrees clockwise from 12 o'clock, the way the finger
 *  went). Turning the other way lowers it. `residue_deg` keeps the part of a turn not yet a step (start it at 0). The
 *  dial stops at its first and last step (it does not wrap round), and a turn past an end is not kept. */
int amb_dial_turn(int step, float *residue_deg, float from_deg, float to_deg, int count);

/** Milliseconds left of a `total_ms` timer started at `started_us`, at `now_us` (esp_timer's clock). Never negative. */
int64_t amb_remaining_ms(int64_t started_us, int64_t now_us, int64_t total_ms);

/** "29:59", "120:00": minutes and seconds with the seconds rounded up, so the last second reads 00:01. */
void amb_format_remaining(int64_t remaining_ms, char *out, size_t size);

/** The index `step` places away from `index` in a list of `count`, wrapping around (step -1: the one before). */
int amb_next_index(int index, int count, int step);

#ifdef __cplusplus
}
#endif
