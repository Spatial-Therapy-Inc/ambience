// Startup is local only. A button press checks R2 and downloads missing extras on one background task.
#pragma once

#include <stdbool.h>

#include "library.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    SYNC_IDLE = 0,
    SYNC_PARTIAL,       // some of the last server list is missing
    SYNC_WAITING_NET,
    SYNC_CHECKING,
    SYNC_DOWNLOADING,
    SYNC_DONE,
    SYNC_NO_STORAGE,
    SYNC_NO_NETWORK,
    SYNC_FAILED,
} sync_phase_t;

/** Read the local library and last server list once, before the screen starts. Never starts Wi-Fi. */
void sync_init(void);
/** Request a fresh server list, even if the last one was complete. Ignores repeated taps while busy. */
void sync_start(void);
sync_phase_t sync_phase(void);
bool sync_busy(void);
/** Files checked against the fresh manifest, separate from the number of playable sounds. */
void sync_check_progress(int *checked, int *total);
/** Verified extras, including those already on the card, and total extras. */
void sync_progress(int *done, int *total);

/** Copy a new snapshot of playable extras if one is ready. Start with *seen = 0 and current = NULL. */
bool sync_sounds_since(int *seen, lib_t *out, const char *current);

#ifdef __cplusplus
}
#endif
