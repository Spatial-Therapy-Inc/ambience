// Exercise the same embedded files and the same reader as the device, without a card.
#include <assert.h>
#include <stdio.h>
#include <string.h>

#include "builtin.h"
#include "ogg_opus.h"

static int packets(ogg_t *o) {
    uint8_t packet[1276];  // yaykit_speak's limit
    int count = 0, n;
    while ((n = ogg_next(o, packet, sizeof(packet))) > 0) count++;
    assert(n == 0);
    return count;
}

int main(void) {
    lib_t card = {0};
    assert(builtin_count() == 4);
    for (int i = 0; i < builtin_count(); i++) {
        const lib_sound_t *s = sound_at(&card, i);
        assert(lib_valid_id(s->id) && s->zh[0] && s->en[0]);
        const builtin_file_t *audio = builtin_file(s->id, LIB_PART_AUDIO);
        FILE *f = fmemopen((void *)audio->start, audio->end - audio->start, "rb");
        ogg_t o;
        assert(f && ogg_begin(&o, f));
        int n = packets(&o);
        assert(n > 100 && ogg_rewind(&o) && packets(&o) == n);
        fclose(f);
        for (int p = LIB_PART_IMAGE; p <= LIB_PART_PREVIEW; p++) {
            const builtin_file_t *jpg = builtin_file(s->id, p);
            assert(jpg && jpg->end - jpg->start > 4);
            assert(jpg->start[0] == 0xff && jpg->start[1] == 0xd8);
            assert(jpg->end[-2] == 0xff && jpg->end[-1] == 0xd9);
        }
        card.sounds[card.count++] = *s;
        printf("ok: %s, %d packets per loop and both pictures\n", s->id, n);
    }
    // An old card has copies of the built-ins. A server list may repeat an id.
    strcpy(card.sounds[card.count++].id, "wind");
    strcpy(card.sounds[card.count++].id, "wind");
    strcpy(card.sounds[card.count++].id, "sea");
    extras_only(&card);
    assert(card.count == 2);
    assert(strcmp(sound_at(&card, 0)->id, "calming-rain") == 0);
    assert(strcmp(sound_at(&card, builtin_count())->id, "wind") == 0);
    assert(strcmp(sound_at(&card, builtin_count() + 1)->id, "sea") == 0);
    assert(!builtin_file("wind", LIB_PART_AUDIO));
    lib_t full = {.count = LIB_MAX_SOUNDS};
    assert(sound_at(&full, builtin_count() + LIB_MAX_SOUNDS - 1) == &full.sounds[LIB_MAX_SOUNDS - 1]);
    printf("ok: presets remain available, no duplicate downloads, full card fits\n");
}
