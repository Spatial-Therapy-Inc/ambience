// Host tests for the library rules: safe ids and hashes, and what a sync has to download or delete.
#include <assert.h>
#include <stdio.h>
#include <string.h>

#include "library.h"

/** A sound whose three files all have this size and this hash digit. */
static void add(lib_t *lib, const char *id, uint32_t size, char sha_digit) {
    lib_sound_t *s = &lib->sounds[lib->count++];
    memset(s, 0, sizeof(*s));
    strcpy(s->id, id);
    strcpy(s->en, id);
    strcpy(s->zh, id);
    for (int p = 0; p < LIB_PARTS; p++) {
        s->file[p].size = size;
        memset(s->file[p].sha256, sha_digit, LIB_SHA_LEN);
    }
}

int main(void) {
    // Ids become file names, so only a safe set gets through.
    assert(lib_valid_id("rain"));
    assert(lib_valid_id("rain-forest-2"));
    assert(lib_valid_id("a"));
    assert(!lib_valid_id(""));
    assert(!lib_valid_id(NULL));
    assert(!lib_valid_id("../etc"));
    assert(!lib_valid_id("Rain"));
    assert(!lib_valid_id("rain.opus"));
    assert(!lib_valid_id("-rain"));
    assert(!lib_valid_id("rain-"));
    assert(!lib_valid_id("a/b"));
    char long_id[LIB_ID_MAX + 1];
    memset(long_id, 'a', LIB_ID_MAX);
    long_id[LIB_ID_MAX] = '\0';
    assert(!lib_valid_id(long_id));
    long_id[LIB_ID_MAX - 1] = '\0';
    assert(lib_valid_id(long_id));
    printf("ok: ids\n");

    assert(lib_valid_sha256("0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef"));
    assert(!lib_valid_sha256("0123456789ABCDEF0123456789abcdef0123456789abcdef0123456789abcdef"));
    assert(!lib_valid_sha256("0123"));
    assert(!lib_valid_sha256(NULL));
    printf("ok: sha256\n");

    // First sync: nothing on the card, every sound comes down.
    lib_t want = {0}, have = {0};
    add(&want, "rain", 100, 'a');
    add(&want, "wind", 200, 'b');
    lib_plan_t plan;
    lib_plan(&want, &have, &plan);
    assert(plan.downloads == 2);
    assert(!plan.keep[0] && !plan.keep[1]);
    printf("ok: first sync downloads all\n");

    // Second sync, nothing changed on the server: nothing to do.
    have = want;
    lib_plan(&want, &have, &plan);
    assert(plan.downloads == 0);
    assert(plan.keep[0] && plan.keep[1]);
    assert(!plan.stale[0] && !plan.stale[1]);
    printf("ok: unchanged needs nothing\n");

    // The server replaces "wind" (new hash), drops "rain", adds "sea". "rain" on the card goes; "wind" and "sea" come.
    lib_t next = {0};
    add(&next, "wind", 210, 'c');
    add(&next, "sea", 300, 'd');
    lib_plan(&next, &have, &plan);
    assert(plan.downloads == 2);
    assert(!plan.keep[0] && !plan.keep[1]);  // wind changed, sea is new
    assert(plan.stale[0] == true);           // rain is not wanted any more
    assert(plan.stale[1] == false);          // wind is still wanted
    printf("ok: changed, removed and new\n");

    // Same hash but a different size is not the same file.
    lib_t size_changed = {0};
    add(&size_changed, "rain", 101, 'a');
    lib_plan(&size_changed, &have, &plan);
    assert(plan.downloads == 1 && !plan.keep[0]);
    printf("ok: size change counts\n");

    // A changed picture alone brings the whole sound down again: the three files are kept together.
    lib_t picture_changed = have;
    memset(picture_changed.sounds[0].file[LIB_PART_IMAGE].sha256, 'e', LIB_SHA_LEN);
    lib_plan(&want, &picture_changed, &plan);
    assert(!plan.keep[0] && plan.keep[1]);
    assert(plan.downloads == 1);
    printf("ok: a changed picture counts\n");

    // Complete only against the server's whole manifest (the device test of 0.1.8): a first download cut short after
    // one sound left a library of that one sound, which used to count as complete, so the rest never came down.
    lib_t partial = {0};
    add(&partial, "rain", 100, 'a');
    assert(!lib_covers(&want, &partial));  // wind is missing: go to the network
    assert(lib_covers(&want, &want));      // every sound kept
    lib_t nothing_read = {0};
    assert(!lib_covers(&nothing_read, &want));  // the server's manifest never read: not known to be complete
    assert(!lib_covers(&picture_changed, &want) && !lib_covers(&want, &picture_changed));  // a changed file counts
    lib_t more = want;
    add(&more, "sea", 300, 'd');
    assert(lib_covers(&want, &more));  // an extra sound on the card does not make it incomplete
    printf("ok: complete only with every sound of the server\n");

    // The names on the card and on the server.
    assert(strcmp(lib_part_suffix(LIB_PART_AUDIO), ".opus") == 0);
    assert(strcmp(lib_part_suffix(LIB_PART_IMAGE), ".bin") == 0);
    assert(strcmp(lib_part_suffix(LIB_PART_PREVIEW), ".preview.bin") == 0);
    printf("ok: suffixes\n");

    printf("all library tests passed\n");
    return 0;
}
