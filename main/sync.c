#include "sync.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#include "esp_heap_caps.h"
#include "esp_log.h"
#include "fetch.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "library.h"
#include "manifest.h"
#include "mbedtls/sha256.h"
#include "store.h"
#include "yaykit_wifi.h"

static const char *TAG = "ambience";
#define WIFI_WAIT_MS 60000
#define MANIFEST_TRIES 5
#define MANIFEST_WAIT_MS 20000
#define MANIFEST_MAX (64 * 1024)
#define TASK_STACK 12288
#define HELPER_STACK 6144  // internal RAM, for the moment it runs (on_internal_stack)

// The three libraries are on the heap (PSRAM): 32 sounds of three files are about 11 KB each, too much for the internal
// RAM. Made once, in sync_start(), before the task runs.
typedef struct {
    lib_t want, have, next;
} sync_libs_t;
static sync_libs_t *s_libs;
static lib_plan_t s_plan;

static volatile sync_phase_t s_phase;
static volatile int s_done, s_total, s_failures;
static bool s_started;
// The sounds verified on the card (s_libs->next), for the screen to take as each one comes down: changed only under the
// lock, and s_added goes up after each sound is added.
static SemaphoreHandle_t s_next_lock;
static volatile int s_added;

/** The file's SHA-256 is the manifest's (and its size too): a file copied by hand is as good as a download. */
static bool file_matches(const char *path, const lib_file_t *f) {
    FILE *fp = fopen(path, "rb");
    if (!fp) {
        ESP_LOGW(TAG, "%s: missing", path);
        return false;
    }
    uint8_t *buf = malloc(8192);
    mbedtls_sha256_context ctx;
    mbedtls_sha256_init(&ctx);
    mbedtls_sha256_starts(&ctx, 0);
    uint32_t total = 0;
    size_t n;
    while (buf && (n = fread(buf, 1, 8192, fp)) > 0) {
        mbedtls_sha256_update(&ctx, buf, n);
        total += (uint32_t)n;
    }
    const bool read_ok = buf && ferror(fp) == 0;
    fclose(fp);
    free(buf);
    uint8_t digest[32];
    mbedtls_sha256_finish(&ctx, digest);
    mbedtls_sha256_free(&ctx);
    if (!read_ok || total != f->size) {
        ESP_LOGW(TAG, "%s: %u bytes, want %u (read %s)", path, (unsigned)total, (unsigned)f->size, read_ok ? "ok" : "failed");
        return false;
    }
    char hex[LIB_SHA_LEN + 1];
    for (int i = 0; i < 32; i++) snprintf(hex + 2 * i, 3, "%02x", digest[i]);
    if (strcmp(hex, f->sha256) != 0) {
        ESP_LOGW(TAG, "%s: hash %s, want %s", path, hex, f->sha256);
        return false;
    }
    return true;
}

/** All three files of a sound are on the card and match the manifest by hash. */
static bool sound_matches(const lib_sound_t *s) {
    for (int p = 0; p < LIB_PARTS; p++) {
        char path[160];
        store_sound_path(s->id, (lib_part_t)p, false, path, sizeof(path));
        if (!file_matches(path, &s->file[p])) return false;
    }
    return true;
}

/** All three files of a sound are on the card, with the sizes the manifest gives. */
static bool files_present(const lib_sound_t *s) {
    for (int p = 0; p < LIB_PARTS; p++) {
        char path[160];
        store_sound_path(s->id, (lib_part_t)p, false, path, sizeof(path));
        struct stat st;
        if (stat(path, &st) != 0 || (uint32_t)st.st_size != s->file[p].size) return false;
    }
    return true;
}

/** Removes every file of a sound (its temporary copies too). */
static void remove_sound_files(const char *id) {
    if (!store_write_begin()) return;  // leaving: the next sync removes them
    char path[160];
    for (int p = 0; p < LIB_PARTS; p++) {
        store_sound_path(id, (lib_part_t)p, false, path, sizeof(path));
        remove(path);
        store_sound_path(id, (lib_part_t)p, true, path, sizeof(path));
        remove(path);
    }
    store_write_end();
}

/** Keeps what is already right, removes what is no longer published or has changed, and writes the plan's state. */
static void prepare(void) {
    xSemaphoreTake(s_next_lock, portMAX_DELAY);
    memset(&s_libs->next, 0, sizeof(s_libs->next));
    for (int i = 0; i < s_libs->have.count; i++) {
        if (s_plan.stale[i]) remove_sound_files(s_libs->have.sounds[i].id);
    }
    for (int i = 0; i < s_libs->want.count; i++) {
        if (s_plan.keep[i]) {
            s_libs->next.sounds[s_libs->next.count++] = s_libs->want.sounds[i];
        } else {
            remove_sound_files(s_libs->want.sounds[i].id);  // changed: the old copies are no good any more
        }
    }
    xSemaphoreGive(s_next_lock);
    store_save_library(&s_libs->next);
}

/** Downloads one file of a sound into place. */
static bool download_part(const lib_sound_t *s, lib_part_t part) {
    char url[256], tmp[160], final[160];
    snprintf(url, sizeof(url), "%s%s%s", AMB_BASE_URL, s->id, lib_part_suffix(part));
    store_sound_path(s->id, part, true, tmp, sizeof(tmp));
    store_sound_path(s->id, part, false, final, sizeof(final));
    if (!store_write_begin()) return false;  // leaving: nothing new starts on the card
    FILE *f = fopen(tmp, "wb");
    if (!f) {
        store_write_end();
        return false;
    }
    const esp_err_t err = fetch_file(url, f, s->file[part].size, s->file[part].sha256, store_leaving);
    const bool closed = fclose(f) == 0;
    bool kept = err == ESP_OK && closed;
    if (!kept) {
        ESP_LOGW(TAG, "%s%s not kept (%s)", s->id, lib_part_suffix(part), esp_err_to_name(err));
        if (!store_leaving()) remove(tmp);  // leaving: the .part stays, and the next download writes over it
    } else {
        remove(final);
        kept = rename(tmp, final) == 0;
        if (!kept) remove(tmp);
    }
    store_write_end();
    return kept;
}

/** Downloads the three files of one sound; the library on the card lists it only once all three are verified. */
static bool download(const lib_sound_t *s) {
    for (int p = 0; p < LIB_PARTS; p++) {
        if (!download_part(s, (lib_part_t)p)) {
            s_done += LIB_PARTS - p;  // the rest of this sound is not fetched: it still counts as passed
            return false;
        }
        s_done++;
    }
    xSemaphoreTake(s_next_lock, portMAX_DELAY);
    s_libs->next.sounds[s_libs->next.count++] = *s;
    xSemaphoreGive(s_next_lock);
    s_added++;  // the screen can show it now
    return store_save_library(&s_libs->next);
}

/** What on_internal_stack() runs, and how it came out. */
typedef struct {
    bool (*fn)(void);
    bool result;
    TaskHandle_t waiter;
} helper_t;

static void helper_task(void *arg) {
    helper_t *h = arg;
    h->result = h->fn();
    xTaskNotifyGive(h->waiter);
    vTaskDelete(NULL);
}

/** fn() on a short-lived task whose stack is in internal RAM (xTaskCreate's always is), waited for. The sync task's
 *  stack is in PSRAM, and nothing that reads or writes the flash may run on such a stack: the cache is off meanwhile,
 *  and ESP-IDF asserts (esp_task_stack_is_sane_cache_disabled). yk_wifi_start() reads NVS (the saved networks) from
 *  development kit 1.13 on, and holding the card may too: both go through here. */
static bool on_internal_stack(bool (*fn)(void)) {
    helper_t h = {.fn = fn, .result = false, .waiter = xTaskGetCurrentTaskHandle()};
    if (xTaskCreate(helper_task, "amb_help", HELPER_STACK, &h, 4, NULL) != pdPASS) {
        ESP_LOGW(TAG, "no helper task");
        return false;
    }
    ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
    return h.result;
}

static bool wifi_start(void) { return yk_wifi_start() == ESP_OK; }

/** True when the card has every sound of the server's manifest as the last sync read it (server.json), each listed in
 *  the card's library with all its files there: nothing to download, so no network. Checked against the server's copy,
 *  not only the sounds kept so far: a first download cut short (the app left, the power went, a file stalled) leaves
 *  a library of some of the sounds, which is not complete, and the next open goes on downloading the rest. */
static bool card_complete(const lib_t *have) {
    store_load_server(&s_libs->want);  // want is read from the server again when this is false
    if (!lib_covers(&s_libs->want, have)) return false;
    for (int i = 0; i < s_libs->want.count; i++) {
        if (!files_present(&s_libs->want.sounds[i])) return false;
    }
    return true;
}

static void run_sync(void) {
    s_failures = 0;
    if (!store_ready() && !on_internal_stack(store_mount)) {  // the card may have been put in since the start
        s_phase = SYNC_NO_STORAGE;
        return;
    }
    store_load_library(&s_libs->have);
    // Everything is on the card: no Wi-Fi and no server. The network comes up only when a sound is missing.
    if (card_complete(&s_libs->have)) {
        s_phase = SYNC_DONE;
        return;
    }
    s_phase = SYNC_WAITING_NET;
    if (!on_internal_stack(wifi_start) || !yk_wifi_wait_connected(WIFI_WAIT_MS)) {
        s_phase = SYNC_DONE;  // no network: the sounds on the card still play, and nothing is judged a failure
        return;
    }
    s_phase = SYNC_CHECKING;
    // The server is often slow to answer just after the Wi-Fi joins: the manifest is asked for again, a while later,
    // before the sync gives up (the screen says so only then).
    char *text = NULL;
    for (int tries = 1; fetch_text(AMB_BASE_URL "manifest.json", MANIFEST_MAX, &text) != ESP_OK; tries++) {
        if (tries >= MANIFEST_TRIES) {
            s_phase = SYNC_FAILED;
            return;
        }
        vTaskDelay(pdMS_TO_TICKS(MANIFEST_WAIT_MS));
    }
    const int usable = manifest_parse(text, &s_libs->want);
    free(text);
    if (usable < 0) {
        s_phase = SYNC_FAILED;
        return;
    }
    // What a complete card has, for the next open to judge by without the network (card_complete). Saved before any
    // download, so a sync cut short is known to be short.
    if (!store_save_server(&s_libs->want)) ESP_LOGW(TAG, "server manifest not kept: the next open checks again");
    lib_plan(&s_libs->want, &s_libs->have, &s_plan);
    // The card's list is a shortcut, not the truth: a sound it lists is kept only while its files are there with the
    // right sizes, and a sound it does not list (copied by hand, say) is kept when its files match the hashes.
    for (int i = 0; i < s_libs->want.count; i++) {
        const lib_sound_t *w = &s_libs->want.sounds[i];
        if (s_plan.keep[i] && !files_present(w)) {
            s_plan.keep[i] = false;
            s_plan.downloads++;
        } else if (!s_plan.keep[i] && sound_matches(w)) {
            s_plan.keep[i] = true;
            s_plan.downloads--;
        }
    }
    prepare();
    ESP_LOGW(TAG, "plan: %d of %d sounds to download", s_plan.downloads, s_libs->want.count);
    if (s_plan.downloads == 0) {
        s_phase = SYNC_DONE;
        return;
    }
    // Progress counts the whole library's files (a sound is three of them), the ones already on the card too: a
    // download that goes on from last time starts where it stopped, not at nought. Set before the phase says so.
    s_total = s_libs->want.count * LIB_PARTS;
    s_done = (s_libs->want.count - s_plan.downloads) * LIB_PARTS;
    s_phase = SYNC_DOWNLOADING;
    for (int i = 0; i < s_libs->want.count && !store_leaving(); i++) {
        if (s_plan.keep[i]) continue;
        if (!download(&s_libs->want.sounds[i])) s_failures++;
    }
    s_phase = SYNC_DONE;
    ESP_LOGI(TAG, "sync done: %d of %d files, %d sounds failed", s_done, s_total, s_failures);
}

static void sync_task(void *arg) {
    (void)arg;
    run_sync();
    vTaskDelete(NULL);
}

void sync_start(void) {
    if (s_started) return;
    s_started = true;
    s_libs = heap_caps_calloc(1, sizeof(*s_libs), MALLOC_CAP_SPIRAM);
    s_next_lock = xSemaphoreCreateMutex();
    if (!s_libs || !s_next_lock) {
        s_phase = SYNC_FAILED;
        ESP_LOGE(TAG, "no memory for the library");
        return;
    }
    if (xTaskCreatePinnedToCoreWithCaps(sync_task, "amb_sync", TASK_STACK, NULL, 3, NULL, 0, MALLOC_CAP_SPIRAM) !=
        pdPASS) {
        s_phase = SYNC_FAILED;
        ESP_LOGE(TAG, "no sync task");
    }
}

sync_phase_t sync_phase(void) { return s_phase; }

void sync_progress(int *done, int *total) {
    *done = s_done;
    *total = s_total;
}

int sync_failures(void) { return s_failures; }

bool sync_sounds_since(int *seen, lib_t *out) {
    const int added = s_added;
    if (added == *seen || !s_libs || !s_next_lock) return false;
    xSemaphoreTake(s_next_lock, portMAX_DELAY);
    *out = s_libs->next;
    xSemaphoreGive(s_next_lock);
    *seen = added;
    return true;
}
