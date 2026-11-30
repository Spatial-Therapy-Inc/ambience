// Where the sounds live and what the app keeps in NVS. Every file operation of the app goes through here, so the
// place the sounds are stored is one decision (AMB_SOUNDS) and one function (store_ready).
#pragma once

#include <stdbool.h>
#include <stddef.h>

#include "library.h"

#ifdef __cplusplus
extern "C" {
#endif

// The TF card goes through yaykit_tf (review rule F-08): the app holds it from the start, and keeps to its own
// directory there (yk_tf_dir(), /sdcard/apps/ambience). The sounds live in AMB_SOUNDS inside it.
#define AMB_SOUNDS "sounds"

/** Holds the TF card (yk_tf_acquire) if it is not held yet, and makes AMB_SOUNDS. False when there is no usable card.
 *  Called again later when the card may have been put in since. Not on the screen's task: it can take a second. */
bool store_mount(void);
/** The directory exists and can be written. */
bool store_ready(void);
/** The full path of AMB_SOUNDS, for listing it. False when it does not fit. */
bool store_dir(char *out, size_t size);

/** Around every write to the card (a download, the library, a pushed piece): false once the app is leaving, and then
 *  the write is not started. Writes may nest. */
bool store_write_begin(void);
void store_write_end(void);
/** The app is leaving: a download under way stops at its next piece. */
bool store_leaving(void);
/** From yk_app_on_leave: no write starts from now on, and the one under way gets up to `wait_ms` to close its file. */
void store_leave(int wait_ms);

/** "<AMB_SOUNDS>/<name>" in the app's directory, into `out`. False when it does not fit. */
bool store_path(const char *name, char *out, size_t size);
/** The file of one part of a sound ("<AMB_SOUNDS>/<id>.opus" and so on), or its temporary copy (".part" added). */
bool store_sound_path(const char *id, lib_part_t part, bool partial, char *out, size_t size);

/** The verified library on the card (the sounds the sync has kept, in manifest.json there). An empty library when
 *  there is none. */
void store_load_library(lib_t *out);
/** Writes the verified library, through a temporary file so a cut-off write never leaves half a manifest. */
bool store_save_library(const lib_t *lib);
/** The server's manifest as the last sync read it (server.json): what a complete card has. Empty when never read. */
void store_load_server(lib_t *out);
bool store_save_server(const lib_t *lib);

/** The dial's step (AMB_DURATION_*) and the last sound played. */
int store_duration(void);
void store_save_duration(int index);
bool store_last_sound(char *id, size_t size);
void store_save_last_sound(const char *id);


#ifdef __cplusplus
}
#endif
