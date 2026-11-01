// The library's JSON: the server's manifest.json and the copy kept on the card. Parsing skips what it cannot use
// (an unsafe id, a bad SHA-256), so one bad entry never hides the rest.
#pragma once

#include "library.h"

#ifdef __cplusplus
extern "C" {
#endif

/** Fills `out` from manifest JSON text. Returns how many sounds were usable (0 is fine), or -1 when the text is not
 *  a manifest at all. */
int manifest_parse(const char *json, lib_t *out);

/** The library as JSON text (free() it), the same shape manifest_parse() reads. NULL when out of memory. */
char *manifest_print(const lib_t *lib);

#ifdef __cplusplus
}
#endif
