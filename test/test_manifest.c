// Host tests for the manifest JSON: what is read, what is skipped, and the round trip through the card's copy.
#include <assert.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>

#include "manifest.h"

#define SHA_A "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa"
#define SHA_B "bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb"

int main(void) {
    // Not JSON, and JSON without a sounds array.
    lib_t lib;
    assert(manifest_parse("not json", &lib) == -1);
    assert(manifest_parse("{\"version\":1}", &lib) == -1);
    printf("ok: rejects non-manifests\n");

    // Two good sounds (one with only an English name), and four bad ones: a path in the id, a short hash in the audio,
    // no size, and no picture.
    const char *json =
        "{\"version\":2,\"sounds\":["
        "{\"id\":\"rain\",\"audio\":{\"size\":1234,\"sha256\":\"" SHA_A "\"},"
        " \"image\":{\"size\":434324,\"sha256\":\"" SHA_B "\"},"
        " \"preview\":{\"size\":80012,\"sha256\":\"" SHA_A "\"},"
        " \"name\":{\"zh\":\"雨声\",\"en\":\"Rain\"}},"
        "{\"id\":\"fire\",\"audio\":{\"size\":99,\"sha256\":\"" SHA_B "\"},"
        " \"image\":{\"size\":434324,\"sha256\":\"" SHA_A "\"},"
        " \"preview\":{\"size\":80012,\"sha256\":\"" SHA_B "\"},"
        " \"name\":{\"en\":\"Fire\"}},"
        "{\"id\":\"../x\",\"audio\":{\"size\":5,\"sha256\":\"" SHA_A "\"},"
        " \"image\":{\"size\":5,\"sha256\":\"" SHA_A "\"},"
        " \"preview\":{\"size\":5,\"sha256\":\"" SHA_A "\"}},"
        "{\"id\":\"short\",\"audio\":{\"size\":5,\"sha256\":\"abc\"},"
        " \"image\":{\"size\":5,\"sha256\":\"" SHA_A "\"},"
        " \"preview\":{\"size\":5,\"sha256\":\"" SHA_A "\"}},"
        "{\"id\":\"nosize\",\"audio\":{\"sha256\":\"" SHA_A "\"},"
        " \"image\":{\"size\":5,\"sha256\":\"" SHA_A "\"},"
        " \"preview\":{\"size\":5,\"sha256\":\"" SHA_A "\"}},"
        "{\"id\":\"nopicture\",\"audio\":{\"size\":5,\"sha256\":\"" SHA_A "\"}}"
        "]}";
    assert(manifest_parse(json, &lib) == 2);
    assert(strcmp(lib.sounds[0].id, "rain") == 0);
    assert(strcmp(lib.sounds[0].zh, "雨声") == 0);
    assert(strcmp(lib.sounds[0].en, "Rain") == 0);
    assert(lib.sounds[0].file[LIB_PART_AUDIO].size == 1234);
    assert(strcmp(lib.sounds[0].file[LIB_PART_AUDIO].sha256, SHA_A) == 0);
    assert(lib.sounds[0].file[LIB_PART_IMAGE].size == 434324);
    assert(strcmp(lib.sounds[0].file[LIB_PART_IMAGE].sha256, SHA_B) == 0);
    assert(lib.sounds[0].file[LIB_PART_PREVIEW].size == 80012);
    // No Chinese name: the English one stands in for it.
    assert(strcmp(lib.sounds[1].zh, "Fire") == 0);
    assert(strcmp(lib.sounds[1].en, "Fire") == 0);
    printf("ok: good entries kept, bad ones skipped\n");

    // The card's copy: print, then read back the same.
    char *text = manifest_print(&lib);
    assert(text);
    lib_t again;
    assert(manifest_parse(text, &again) == 2);
    assert(strcmp(again.sounds[0].zh, "雨声") == 0);
    assert(again.sounds[1].file[LIB_PART_AUDIO].size == 99);
    assert(strcmp(again.sounds[1].file[LIB_PART_AUDIO].sha256, SHA_B) == 0);
    assert(strcmp(again.sounds[1].file[LIB_PART_PREVIEW].sha256, SHA_B) == 0);
    free(text);
    printf("ok: round trip\n");

    // An empty manifest is fine: the server may have nothing yet.
    assert(manifest_parse("{\"sounds\":[]}", &lib) == 0);
    printf("ok: empty\n");

    printf("all manifest tests passed\n");
    return 0;
}
