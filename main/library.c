#include "library.h"

#include <string.h>

bool lib_valid_id(const char *id) {
    const size_t n = id ? strlen(id) : 0;
    if (n < 1 || n > LIB_ID_MAX - 1) return false;
    if (id[0] == '-' || id[n - 1] == '-') return false;
    for (size_t i = 0; i < n; i++) {
        const char c = id[i];
        const bool ok = (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-';
        if (!ok) return false;
    }
    return true;
}

bool lib_valid_sha256(const char *hex) {
    if (!hex || strlen(hex) != LIB_SHA_LEN) return false;
    for (int i = 0; i < LIB_SHA_LEN; i++) {
        const char c = hex[i];
        if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'))) return false;
    }
    return true;
}

const char *lib_part_suffix(lib_part_t part) {
    static const char *const SUFFIX[LIB_PARTS] = {".opus", ".bin", ".preview.bin"};
    return part < LIB_PARTS ? SUFFIX[part] : "";
}

const lib_sound_t *lib_find(const lib_t *lib, const char *id) {
    for (int i = 0; i < lib->count; i++) {
        if (!strcmp(lib->sounds[i].id, id)) return &lib->sounds[i];
    }
    return NULL;
}

/** Index in `have` of the sound with this id, or -1. */
static int find_index(const lib_t *lib, const char *id) {
    for (int i = 0; i < lib->count; i++) {
        if (!strcmp(lib->sounds[i].id, id)) return i;
    }
    return -1;
}

/** The same file: same size and same SHA-256. */
static bool same_file(const lib_file_t *a, const lib_file_t *b) {
    return a->size == b->size && !strcmp(a->sha256, b->sha256);
}

void lib_plan(const lib_t *want, const lib_t *have, lib_plan_t *plan) {
    memset(plan, 0, sizeof(*plan));
    for (int i = 0; i < want->count; i++) {
        const lib_sound_t *w = &want->sounds[i];
        const lib_sound_t *h = lib_find(have, w->id);
        // A sound is kept only when all its files are the same: a changed picture brings the sound down again.
        bool same = h != NULL;
        for (int p = 0; same && p < LIB_PARTS; p++) same = same_file(&h->file[p], &w->file[p]);
        plan->keep[i] = same;
        if (!same) plan->downloads++;
    }
    for (int i = 0; i < have->count; i++) {
        plan->stale[i] = find_index(want, have->sounds[i].id) < 0;
    }
}

bool lib_covers(const lib_t *want, const lib_t *have) {
    if (!want->count) return false;  // never read the server's manifest: nothing says the card is complete
    lib_plan_t plan;
    lib_plan(want, have, &plan);
    return plan.downloads == 0;
}
