#include "builtin.h"

#include <string.h>

// ESP-IDF's EMBED_FILES gives each file a start and an end in read-only flash.
#define DECLARE(name) extern const uint8_t _binary_##name##_start[], _binary_##name##_end[]
#define TRACK(name) DECLARE(name##_opus); DECLARE(name##_jpg); DECLARE(name##_preview_jpg)
TRACK(calming_rain);
TRACK(ocean_waves);
TRACK(crackling_fire);
TRACK(birds_in_forest);

#define FILE_DATA(name) {_binary_##name##_start, _binary_##name##_end}
#define MEDIA(name) {FILE_DATA(name##_opus), FILE_DATA(name##_jpg), FILE_DATA(name##_preview_jpg)}
static const struct {
    lib_sound_t sound;
    builtin_file_t files[LIB_PARTS];
} tracks[] = {
    {{.id = "calming-rain", .zh = "舒缓细雨", .en = "Calming rain"}, MEDIA(calming_rain)},
    {{.id = "ocean-waves", .zh = "海浪", .en = "Ocean waves"}, MEDIA(ocean_waves)},
    {{.id = "crackling-fire", .zh = "噼啪炉火", .en = "Crackling fire"}, MEDIA(crackling_fire)},
    {{.id = "birds-in-forest", .zh = "林间鸟鸣", .en = "Birds in the forest"}, MEDIA(birds_in_forest)},
};

int builtin_count(void) { return sizeof(tracks) / sizeof(tracks[0]); }

const lib_sound_t *sound_at(const lib_t *extras, int index) {
    return index < builtin_count() ? &tracks[index].sound : &extras->sounds[index - builtin_count()];
}

const builtin_file_t *builtin_file(const char *id, lib_part_t part) {
    for (int i = 0; i < builtin_count(); i++) {
        if (!strcmp(id, tracks[i].sound.id)) return &tracks[i].files[part];
    }
    return NULL;
}

void extras_only(lib_t *lib) {
    const int count = lib->count;
    lib->count = 0;
    for (int i = 0; i < count; i++) {
        const lib_sound_t *s = &lib->sounds[i];
        if (!builtin_file(s->id, LIB_PART_AUDIO) && !lib_find(lib, s->id)) lib->sounds[lib->count++] = *s;
    }
}
