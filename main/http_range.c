#include "http_range.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

/** The value of a header (after its name), or NULL. Names are not case sensitive. */
static const char *find_header(const char *head, const char *name) {
    const size_t len = strlen(name);
    const char *p = strstr(head, "\r\n");
    while (p) {
        p += 2;
        if (p[0] == '\r') break;  // the blank line: the headers are over
        if (strncasecmp(p, name, len) == 0) return p + len;
        p = strstr(p, "\r\n");
    }
    return NULL;
}

long http_body_length(const char *head, uint32_t offset, uint32_t size) {
    if (strncmp(head, "HTTP/1.", 7) || strlen(head) < 13 || strncmp(head + 8, offset ? " 206 " : " 200 ", 5)) {
        return -1;
    }
    const char *cl = find_header(head, "Content-Length:");
    if (!cl || find_header(head, "Transfer-Encoding:")) return -1;
    char *end;
    const long length = strtol(cl, &end, 10);
    if (length <= 0 || strncmp(end, "\r\n", 2)) return -1;
    if (size && (offset >= size || length != (long)(size - offset))) return -1;
    const char *range = find_header(head, "Content-Range:");
    if (!offset) return range ? -1 : length;
    if (!range || !size) return -1;
    range += strspn(range, " \t");
    char expected[64];
    snprintf(expected, sizeof(expected), "bytes %u-%u/%u\r\n", (unsigned)offset, (unsigned)(size - 1), (unsigned)size);
    return strncmp(range, expected, strlen(expected)) == 0 ? length : -1;
}
