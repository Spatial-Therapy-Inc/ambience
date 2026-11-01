// Brings the card up to the library on the server: once per launch, in its own task. What is on the card is what the
// last sync verified (manifest.json there), so an interrupted sync simply continues next time.
#pragma once

#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    SYNC_IDLE = 0,
    SYNC_WAITING_NET,   // Wi-Fi is still connecting (the screen says nothing about it)
    SYNC_CHECKING,      // asking the server what is there
    SYNC_DOWNLOADING,   // sync_progress() says how far
    SYNC_DONE,          // up to date (sync_failures() may still be non-zero)
    SYNC_NO_NET,        // Wi-Fi did not come up: "回 Yay 设置网络"
    SYNC_NO_STORAGE,    // the card's directory is not there
    SYNC_FAILED,        // the server's manifest could not be fetched or read
} sync_phase_t;

/** Starts the sync task (once; later calls do nothing). Call after yk_wifi_start(). */
void sync_start(void);

sync_phase_t sync_phase(void);
/** Files downloaded so far, and how many files this sync needs (three per sound). */
void sync_progress(int *done, int *total);
/** Downloads that failed in the last sync (each is tried again on the next launch). */
int sync_failures(void);

#ifdef __cplusplus
}
#endif
