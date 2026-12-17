// The first sounds are always in firmware. The card and the download plan only need the extras.
#pragma once

#include "library.h"

typedef struct {
    const uint8_t *start, *end;
} builtin_file_t;

int builtin_count(void);
const lib_sound_t *sound_at(const lib_t *extras, int index);
/** NULL for a sound on the card. */
const builtin_file_t *builtin_file(const char *id, lib_part_t part);
/** Remove the bundled ids and repeats in place, keeping the order of the other sounds. */
void extras_only(lib_t *lib);
