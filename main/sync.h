// Brings the card up to the library on the server, in its own task. A card that already has every sound needs no
// network; without one, the sounds on the card are used as they are. What is on the card is what the last sync
// verified (manifest.json there), and what a complete card has is the server's manifest the last sync read
// (server.json there), so an interrupted sync continues next time.
#pragma once

#include <stdbool.h>

#include "library.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    SYNC_IDLE = 0,
    SYNC_WAITING_NET,   // Wi-Fi is still connecting (the screen says nothing about it)
    SYNC_CHECKING,      // asking the server what is there
    SYNC_DOWNLOADING,   // sync_progress() says how far
    SYNC_DONE,          // up to date (sync_failures() may still be non-zero)
    SYNC_NO_STORAGE,    // the card's directory is not there
    SYNC_FAILED,        // the server's manifest could not be fetched or read
} sync_phase_t;

/** Starts the sync task (once; later calls do nothing). It starts the Wi-Fi itself, and only when a sound is missing. */
void sync_start(void);

sync_phase_t sync_phase(void);
/** The library's files on the card so far, and all of its files (three per sound): the sounds kept from last time
 *  count as done, so a download that goes on starts where it stopped. */
void sync_progress(int *done, int *total);
/** Downloads that failed in the last sync (each is tried again on the next launch). */
int sync_failures(void);

/** While it downloads: when a sound has come down since `*seen` (0 at first), copies the sounds verified on the card
 *  into `out` (the same list manifest.json gets), moves `*seen` on and returns true. Any task; the copy is about 11 KB. */
bool sync_sounds_since(int *seen, lib_t *out);

#ifdef __cplusplus
}
#endif
