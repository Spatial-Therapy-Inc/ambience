#include "manifest.h"

#include <string.h>

#include "cJSON.h"

/** Copies a JSON string into a fixed buffer; false when it is missing or does not fit. */
static bool copy_string(const cJSON *item, char *out, size_t size) {
    if (!cJSON_IsString(item) || !item->valuestring) return false;
    if (strlen(item->valuestring) >= size) return false;
    strcpy(out, item->valuestring);
    return true;
}

/** One file of a sound: {"size": n, "sha256": "..."}. False when it is unusable. */
static bool parse_file(const cJSON *item, lib_file_t *out) {
    const cJSON *size = cJSON_GetObjectItemCaseSensitive(item, "size");
    if (!cJSON_IsNumber(size) || size->valuedouble < 1 || size->valuedouble > 64.0 * 1024 * 1024) return false;
    char sha[LIB_SHA_LEN + 1];
    if (!copy_string(cJSON_GetObjectItemCaseSensitive(item, "sha256"), sha, sizeof(sha))) return false;
    if (!lib_valid_sha256(sha)) return false;
    out->size = (uint32_t)size->valuedouble;
    strcpy(out->sha256, sha);
    return true;
}

/** One entry of "sounds". False when it is unusable; `out` is then left alone. */
static bool parse_entry(const cJSON *entry, lib_sound_t *out) {
    static const char *const KEY[LIB_PARTS] = {"audio", "image", "preview"};
    lib_sound_t s;
    memset(&s, 0, sizeof(s));
    if (!copy_string(cJSON_GetObjectItemCaseSensitive(entry, "id"), s.id, sizeof(s.id))) return false;
    if (!lib_valid_id(s.id)) return false;
    for (int p = 0; p < LIB_PARTS; p++) {
        if (!parse_file(cJSON_GetObjectItemCaseSensitive(entry, KEY[p]), &s.file[p])) return false;
    }

    // Names: zh and en, each falling back to the other, then to the id. Both are only for the screen.
    const cJSON *name = cJSON_GetObjectItemCaseSensitive(entry, "name");
    const cJSON *zh = cJSON_GetObjectItemCaseSensitive(name, "zh");
    const cJSON *en = cJSON_GetObjectItemCaseSensitive(name, "en");
    if (!copy_string(zh, s.zh, sizeof(s.zh))) copy_string(en, s.zh, sizeof(s.zh));
    if (!copy_string(en, s.en, sizeof(s.en))) copy_string(zh, s.en, sizeof(s.en));
    if (!s.zh[0]) strcpy(s.zh, s.id);
    if (!s.en[0]) strcpy(s.en, s.id);
    *out = s;
    return true;
}

int manifest_parse(const char *json, lib_t *out) {
    memset(out, 0, sizeof(*out));
    cJSON *root = cJSON_Parse(json);
    if (!root) return -1;
    const cJSON *sounds = cJSON_GetObjectItemCaseSensitive(root, "sounds");
    if (!cJSON_IsArray(sounds)) {
        cJSON_Delete(root);
        return -1;
    }
    const cJSON *entry = NULL;
    cJSON_ArrayForEach(entry, sounds) {
        if (out->count >= LIB_MAX_SOUNDS) break;
        if (parse_entry(entry, &out->sounds[out->count])) out->count++;
    }
    cJSON_Delete(root);
    return out->count;
}

static cJSON *print_file(const lib_file_t *f) {
    cJSON *o = cJSON_CreateObject();
    if (!o) return NULL;
    cJSON_AddNumberToObject(o, "size", f->size);
    cJSON_AddStringToObject(o, "sha256", f->sha256);
    return o;
}

char *manifest_print(const lib_t *lib) {
    cJSON *root = cJSON_CreateObject();
    cJSON *sounds = cJSON_AddArrayToObject(root, "sounds");
    if (!root || !sounds) {
        cJSON_Delete(root);
        return NULL;
    }
    for (int i = 0; i < lib->count; i++) {
        const lib_sound_t *s = &lib->sounds[i];
        cJSON *entry = cJSON_CreateObject();
        cJSON *name = cJSON_CreateObject();
        if (!entry || !name) {
            cJSON_Delete(entry);
            cJSON_Delete(name);
            cJSON_Delete(root);
            return NULL;
        }
        cJSON_AddStringToObject(entry, "id", s->id);
        cJSON_AddItemToObject(entry, "audio", print_file(&s->file[LIB_PART_AUDIO]));
        cJSON_AddItemToObject(entry, "image", print_file(&s->file[LIB_PART_IMAGE]));
        cJSON_AddItemToObject(entry, "preview", print_file(&s->file[LIB_PART_PREVIEW]));
        cJSON_AddStringToObject(name, "zh", s->zh);
        cJSON_AddStringToObject(name, "en", s->en);
        cJSON_AddItemToObject(entry, "name", name);
        cJSON_AddItemToArray(sounds, entry);
    }
    char *text = cJSON_PrintUnformatted(root);
    cJSON_Delete(root);
    return text;
}
