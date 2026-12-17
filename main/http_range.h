#pragma once

#include <stdint.h>

/** Response body length, or -1 if this isn't the requested file or byte range. Size 0 is the manifest. */
long http_body_length(const char *head, uint32_t offset, uint32_t size);
