// Plays one sound at a time on the speaker, looping until it is stopped. A task reads the file's Opus packets and
// hands them to yaykit_speak; the screen only says what to play.
#pragma once

#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

/** Starts the player's task (once). After yk_speak_init(). */
void player_start(void);

/** Plays the file at `path` from its beginning, in place of whatever plays. Loops until stopped. */
void player_play(const char *path);
/** Stops now (the speaker is quiet when this returns). */
void player_stop(void);
/** Fades out over `ms`, then stops by itself. Nothing when nothing plays. */
void player_fade_out(int ms);

/** A track is running (a fade counts until it is quiet). */
bool player_busy(void);
/** The track running is `path`, and it is not fading. */
bool player_playing(const char *path);

#ifdef __cplusplus
}
#endif
