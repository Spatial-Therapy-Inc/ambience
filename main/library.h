// The sound library: what the server says exists (manifest.json), and what is already on the card (the same
// file, once each sound is verified). Plain C, host tested (test/run.sh).
#pragma once

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define LIB_MAX_SOUNDS 32  // the library has 25 sounds now; more than this are left out of the manifest
#define LIB_ID_MAX 33    // "rain-forest" and such: [a-z0-9-], 1..32 characters
#define LIB_NAME_MAX 49  // a name in UTF-8, 48 bytes (about 16 Chinese characters)
#define LIB_SHA_LEN 64   // SHA-256 in lowercase hex

/** The three files of a sound: the audio, the picture while it plays, and the small picture for the browse page. */
typedef enum { LIB_PART_AUDIO = 0, LIB_PART_IMAGE, LIB_PART_PREVIEW, LIB_PARTS } lib_part_t;

/** The file name after the id: ".opus", ".bin" and ".preview.bin". */
const char *lib_part_suffix(lib_part_t part);

typedef struct {
    uint32_t size;                  // bytes
    char sha256[LIB_SHA_LEN + 1];
} lib_file_t;

typedef struct {
    char id[LIB_ID_MAX];      // the file names: <id>.opus, <id>.bin, <id>.preview.bin
    char zh[LIB_NAME_MAX];    // 雨声
    char en[LIB_NAME_MAX];    // Rain
    lib_file_t file[LIB_PARTS];
} lib_sound_t;

typedef struct {
    int count;
    lib_sound_t sounds[LIB_MAX_SOUNDS];
} lib_t;

/** The id is safe as a file name: [a-z0-9-], 1..32 characters, no leading or trailing '-'. */
bool lib_valid_id(const char *id);
/** Exactly 64 lowercase hex characters. */
bool lib_valid_sha256(const char *hex);

const lib_sound_t *lib_find(const lib_t *lib, const char *id);

typedef struct {
    bool keep[LIB_MAX_SOUNDS];   // in `want` and already in `have` with the same size and SHA-256: nothing to do
    bool stale[LIB_MAX_SOUNDS];  // in `have` but not in `want` (indexed by `have`): its file goes
    int downloads;               // sounds of `want` not kept
} lib_plan_t;

/** What a sync has to do to turn `have` into `want`. A sound whose SHA-256 changed counts as not kept. */
void lib_plan(const lib_t *want, const lib_t *have, lib_plan_t *plan);

/** `have` has every sound of `want` (not empty), each with the same files: nothing is left to download. A library
 *  that has only some of the sounds (a first download cut short, a sound that failed) is not complete. */
bool lib_covers(const lib_t *want, const lib_t *have);

#ifdef __cplusplus
}
#endif
