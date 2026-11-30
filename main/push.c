#include "push.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "esp_console.h"
#include "library.h"
#include "mbedtls/base64.h"
#include "store.h"

#define PUT_RAW 1024                     // bytes of a sound in one command
#define PUT_B64 ((PUT_RAW + 2) / 3 * 4)  // the same in base64: 1368 characters, inside the console's 1536
#define TMP_SUFFIX ".push"               // a file is written under this name until sound_put_end renames it

/** The library's file names only: <id>.opus, <id>.bin, <id>.preview.bin, manifest.json (ids as lib_valid_id). */
static bool name_ok(const char *name) {
    if (!strcmp(name, "manifest.json")) return true;
    static const char *const SUFFIX[] = {".preview.bin", ".opus", ".bin"};
    for (size_t i = 0; i < sizeof(SUFFIX) / sizeof(SUFFIX[0]); i++) {
        const size_t n = strlen(name), k = strlen(SUFFIX[i]);
        if (n > k && !strcmp(name + n - k, SUFFIX[i])) {
            char id[LIB_ID_MAX];
            if (n - k >= sizeof(id)) return false;
            memcpy(id, name, n - k);
            id[n - k] = '\0';
            return lib_valid_id(id);
        }
    }
    return false;
}

static bool tmp_path(const char *name, char *out, size_t size) {
    char tmp[LIB_ID_MAX + 32];
    snprintf(tmp, sizeof(tmp), "%s%s", name, TMP_SUFFIX);
    return store_path(tmp, out, size);
}

static int cmd_sound_put(int argc, char **argv) {
    if (argc != 4) {
        printf("PUT_ERR usage: sound_put <name> <offset> <base64>\n");
        return 1;
    }
    const char *name = argv[1];
    if (!name_ok(name)) {
        printf("PUT_ERR name %s\n", name);
        return 1;
    }
    if (!store_ready()) {
        printf("PUT_ERR no card\n");
        return 1;
    }
    const unsigned long offset = strtoul(argv[2], NULL, 10);
    const size_t b64len = strlen(argv[3]);
    if (b64len == 0 || b64len > PUT_B64) {
        printf("PUT_ERR size %u\n", (unsigned)b64len);
        return 1;
    }
    unsigned char raw[PUT_RAW];
    size_t rawlen = 0;
    if (mbedtls_base64_decode(raw, sizeof(raw), &rawlen, (const unsigned char *)argv[3], b64len) != 0 || rawlen == 0) {
        printf("PUT_ERR base64\n");
        return 1;
    }
    char path[160];
    if (!tmp_path(name, path, sizeof(path))) {
        printf("PUT_ERR path\n");
        return 1;
    }
    // The next piece must start where the file ends: a resend of the same piece (offset 0) starts it again.
    struct stat st;
    const long have = stat(path, &st) == 0 ? (long)st.st_size : 0;
    if (offset != 0 && have != (long)offset) {
        printf("PUT_ERR offset %ld\n", have);  // the host goes on from here
        return 1;
    }
    if (!store_write_begin()) {  // leaving: nothing new starts on the card
        printf("PUT_ERR leaving\n");
        return 1;
    }
    FILE *f = fopen(path, offset == 0 ? "wb" : "ab");
    if (!f) {
        store_write_end();
        printf("PUT_ERR open\n");
        return 1;
    }
    const bool ok = fwrite(raw, 1, rawlen, f) == rawlen && fflush(f) == 0 && fsync(fileno(f)) == 0;
    fclose(f);
    store_write_end();
    if (!ok) {
        printf("PUT_ERR write\n");
        return 1;
    }
    printf("PUT_OK %lu\n", offset + (unsigned long)rawlen);
    return 0;
}

static int cmd_sound_put_end(int argc, char **argv) {
    if (argc != 3) {
        printf("PUT_ERR usage: sound_put_end <name> <size>\n");
        return 1;
    }
    const char *name = argv[1];
    if (!name_ok(name)) {
        printf("PUT_ERR name %s\n", name);
        return 1;
    }
    char tmp[160], final[160];
    if (!tmp_path(name, tmp, sizeof(tmp)) || !store_path(name, final, sizeof(final))) {
        printf("PUT_ERR path\n");
        return 1;
    }
    const unsigned long size = strtoul(argv[2], NULL, 10);
    if (!store_write_begin()) {  // leaving: nothing new starts on the card
        printf("PUT_ERR leaving\n");
        return 1;
    }
    struct stat st;
    if (stat(tmp, &st) != 0 || (unsigned long)st.st_size != size) {
        remove(tmp);
        store_write_end();
        printf("PUT_ERR size %lu\n", size);
        return 1;
    }
    remove(final);
    const bool renamed = rename(tmp, final) == 0;
    if (!renamed) remove(tmp);
    store_write_end();
    if (!renamed) {
        printf("PUT_ERR rename\n");
        return 1;
    }
    printf("PUT_END_OK %s %lu\n", name, size);
    return 0;
}

void push_register(void) {
    const esp_console_cmd_t put = {.command = "sound_put", .help = "write a piece of a sound file to the card",
                                   .func = cmd_sound_put};
    const esp_console_cmd_t put_end = {.command = "sound_put_end", .help = "finish a sound file on the card",
                                       .func = cmd_sound_put_end};
    esp_console_cmd_register(&put);
    esp_console_cmd_register(&put_end);
}
