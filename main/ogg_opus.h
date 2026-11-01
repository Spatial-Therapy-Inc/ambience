// Reads the Opus packets of an Ogg Opus file (.opus), one at a time, straight from a FILE: no page buffer, so it
// fits the app's internal RAM. Mono only (the speaker is mono). Plain C, host tested (test/run.sh).
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

#ifdef __cplusplus
extern "C" {
#endif

#define OGG_PACKET_MAX 4096  // a packet larger than this is an error (an Opus packet is at most a few hundred bytes)

typedef struct {
    FILE *f;
    uint8_t seg[255];  // the lacing values of the current page
    int nseg;          // how many of them the page has
    int iseg;          // the next one to read
} ogg_t;

/** Starts reading `f` (from its beginning): checks the OpusHead and OpusTags packets and skips them. False when the
 *  file is not Ogg Opus with one mono stream. */
bool ogg_begin(ogg_t *o, FILE *f);
/** Starts again from the first audio packet (the loop). False on a read error. */
bool ogg_rewind(ogg_t *o);
/** Copies the next audio packet into `out` and returns its length. 0 at the end of the file; -1 when the file is
 *  broken or a packet does not fit in `cap`. */
int ogg_next(ogg_t *o, uint8_t *out, size_t cap);

#ifdef __cplusplus
}
#endif
