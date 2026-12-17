// HTTPS downloads for the sound library: the manifest as text, and a sound file streamed to the card with its size and
// SHA-256 checked before the caller may keep it.
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

// The manifest and media share one fixed HTTPS host.
#define AMB_BASE_URL "https://ambience.tikpal.cn/Ambient/"

/** GET `url` into a new NUL-terminated buffer of at most `max` bytes (free() it). Requires HTTP 200 and Content-Length. */
esp_err_t fetch_text(const char *url, size_t max, char **out);

/** GET `url` into `out`, which the caller opened for writing. The body must be exactly `size` bytes with this
 *  SHA-256 (lowercase hex). Retry interrupted reads from the last written byte. Discard the file on error.
 *  `stop` (may be NULL) is asked before each piece is written: true ends it with ESP_ERR_INVALID_STATE. */
esp_err_t fetch_file(const char *url, FILE *out, uint32_t size, const char *sha256_hex, bool (*stop)(void));

#ifdef __cplusplus
}
#endif
