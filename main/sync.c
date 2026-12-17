#include "sync.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#include "builtin.h"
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
#include "yaykit_link.h"
#include "yaykit_wifi.h"

static const char *TAG = "ambience";
#define WIFI_WAIT_MS 60000
#define MANIFEST_TRIES 4
#define MANIFEST_WAIT_MS 2000
#define MANIFEST_MAX (64 * 1024)
#define CHECK_BUFFER_SIZE 8192
#define TASK_STACK 12288
#define HELPER_STACK 6144  // internal RAM, for the moment it runs (on_internal_stack)

// The three libraries are on the heap (PSRAM): 32 sounds of three files are about 11 KB each, too much for the internal
// RAM. Made once, in sync_init(), before the task runs.
typedef struct {
    lib_t want, have, next;
    uint8_t repair[LIB_MAX_SOUNDS];
} sync_libs_t;
static sync_libs_t *s_libs;

static volatile sync_phase_t s_phase;
static volatile int s_done, s_total;
static volatile int s_checked, s_check_total;
static TaskHandle_t s_task;
// The sounds verified on the card (s_libs->next), for the screen to take as each one comes down: changed only under the
// lock, and the revision changes with each snapshot.
static SemaphoreHandle_t s_next_lock;
static volatile int s_revision;

typedef enum { FILE_MATCH, FILE_REPAIR, FILE_ERROR } file_check_t;

/** A failed read or hash must not cause a good file to be replaced. */
static file_check_t check_file(const char *path, const lib_file_t *f, uint8_t *buf) {
    FILE *fp = fopen(path, "rb");
    if (!fp) return errno == ENOENT ? FILE_REPAIR : FILE_ERROR;
    mbedtls_sha256_context ctx;
    mbedtls_sha256_init(&ctx);
    bool ok = mbedtls_sha256_starts(&ctx, 0) == 0;
    uint32_t total = 0;
    size_t n;
    while (ok && !store_leaving() && (n = fread(buf, 1, CHECK_BUFFER_SIZE, fp)) > 0) {
        ok = mbedtls_sha256_update(&ctx, buf, n) == 0;
        total += (uint32_t)n;
    }
    uint8_t digest[32];
    ok = ok && !store_leaving() && !ferror(fp) && mbedtls_sha256_finish(&ctx, digest) == 0;
    mbedtls_sha256_free(&ctx);
    if (fclose(fp) != 0 || !ok) return FILE_ERROR;
    if (total != f->size) {
        ESP_LOGW(TAG, "%s: %u bytes, want %u", path, (unsigned)total, (unsigned)f->size);
        return FILE_REPAIR;
    }
    char hex[LIB_SHA_LEN + 1];
    for (int i = 0; i < 32; i++) snprintf(hex + 2 * i, 3, "%02x", digest[i]);
    if (strcmp(hex, f->sha256) != 0) {
        ESP_LOGW(TAG, "%s: hash %s, want %s", path, hex, f->sha256);
        return FILE_REPAIR;
    }
    return FILE_MATCH;
}

/** Manual check only. Each bit records one file to fetch, even for partially downloaded sounds. */
static bool check_files(uint8_t *repair) {
    uint8_t *buf = heap_caps_malloc(CHECK_BUFFER_SIZE, MALLOC_CAP_SPIRAM);
    if (!buf) return false;
    int needed = 0;
    s_check_total = s_libs->want.count * LIB_PARTS;
    for (int i = 0; i < s_libs->want.count; i++) {
        const lib_sound_t *sound = &s_libs->want.sounds[i];
        for (int p = 0; p < LIB_PARTS; p++) {
            char path[160];
            if (store_leaving() || !store_sound_path(sound->id, (lib_part_t)p, false, path, sizeof(path))) {
                free(buf);
                return false;
            }
            const file_check_t result = check_file(path, &sound->file[p], buf);
            if (result == FILE_ERROR) {
                ESP_LOGW(TAG, "cannot verify %s", path);
                free(buf);
                return false;
            }
            if (result == FILE_REPAIR) {
                repair[i] |= 1u << p;
                needed++;
            }
            s_checked++;
        }
    }
    free(buf);
    ESP_LOGI(TAG, "checked %d files, %d to download", s_checked, needed);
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

/** Publish complete entries. Leave individual files of incomplete sounds in place. */
static void prepare(void) {
    xSemaphoreTake(s_next_lock, portMAX_DELAY);
    memset(&s_libs->next, 0, sizeof(s_libs->next));
    for (int i = 0; i < s_libs->have.count; i++) {
        const char *id = s_libs->have.sounds[i].id;
        if (!lib_find(&s_libs->want, id)) remove_sound_files(id);
    }
    for (int i = 0; i < s_libs->want.count; i++) {
        if (!s_libs->repair[i]) {
            s_libs->next.sounds[s_libs->next.count++] = s_libs->want.sounds[i];
        }
    }
    s_total = s_libs->want.count;
    s_done = s_libs->next.count;
    if (s_done < s_total) s_phase = SYNC_DOWNLOADING;
    s_revision++;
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
    if (kept) ESP_LOGI(TAG, "saved %s%s %u", s->id, lib_part_suffix(part), (unsigned)s->file[part].size);
    return kept;
}

/** Repairs a sound; the library on the card lists it only once all three are verified. */
static bool download(const lib_sound_t *s, uint8_t repair) {
    for (int p = 0; p < LIB_PARTS; p++) {
        if (store_leaving()) return false;
        if ((repair & (1u << p)) && !download_part(s, (lib_part_t)p)) return false;
    }
    xSemaphoreTake(s_next_lock, portMAX_DELAY);
    s_libs->next.sounds[s_libs->next.count++] = *s;
    s_revision++;
    s_done++;
    xSemaphoreGive(s_next_lock);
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

void sync_init(void) {
    s_libs = heap_caps_calloc(1, sizeof(*s_libs), MALLOC_CAP_SPIRAM);
    s_next_lock = xSemaphoreCreateMutex();
    if (!s_libs || !s_next_lock) {
        s_phase = SYNC_FAILED;
        return;
    }
    if (!store_mount()) return;  // built-ins work without a card
    store_load_library(&s_libs->have);
    extras_only(&s_libs->have);
    for (int i = 0; i < s_libs->have.count; i++) {
        const lib_sound_t *sound = &s_libs->have.sounds[i];
        if (files_present(sound)) s_libs->next.sounds[s_libs->next.count++] = *sound;
    }
    s_revision++;
    // The cached list changes the button label only. Even an interrupted download waits for a tap.
    store_load_server(&s_libs->want);
    extras_only(&s_libs->want);
    if (s_libs->want.count) s_phase = lib_covers(&s_libs->want, &s_libs->next) ? SYNC_DONE : SYNC_PARTIAL;
}

static void run_sync(void) {
    if (!store_ready() && !on_internal_stack(store_mount)) {
        s_phase = SYNC_NO_STORAGE;
        return;
    }
    store_load_library(&s_libs->have);
    extras_only(&s_libs->have);
    if (!on_internal_stack(wifi_start) || yk_wifi_state() == YK_WIFI_UNCONFIGURED ||
        !yk_wifi_wait_connected(WIFI_WAIT_MS)) {
        s_phase = SYNC_NO_NETWORK;
        return;
    }
    s_phase = SYNC_CHECKING;
    if (!yk_link_ble_active()) yk_wifi_set_awake(true);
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
    if (usable <= 0) {
        s_phase = SYNC_FAILED;
        return;
    }
    extras_only(&s_libs->want);
    if (!store_save_server(&s_libs->want)) ESP_LOGW(TAG, "server manifest not kept");
    uint8_t *repair = s_libs->repair;
    memset(repair, 0, sizeof(s_libs->repair));
    if (!check_files(repair) || store_leaving()) {
        s_phase = SYNC_FAILED;
        return;
    }
    prepare();
    ESP_LOGI(TAG, "plan: %d of %d sounds to repair", s_total - s_done, s_total);
    if (s_done == s_total) {
        s_phase = SYNC_DONE;
        return;
    }
    bool failed = false;
    for (int i = 0; i < s_libs->want.count && !store_leaving(); i++) {
        if (repair[i] && !download(&s_libs->want.sounds[i], repair[i])) failed = true;
    }
    // Finish publishing the plan before the next manual check can reuse it.
    xSemaphoreTake(s_next_lock, portMAX_DELAY);
    s_phase = failed ? SYNC_FAILED : SYNC_DONE;
    xSemaphoreGive(s_next_lock);
}

static void sync_task(void *arg) {
    (void)arg;
    for (;;) {
        ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
        run_sync();
        yk_wifi_set_awake(false);  // also restore modem sleep on every error path
    }
}

bool sync_busy(void) {
    const sync_phase_t phase = s_phase;
    return phase == SYNC_WAITING_NET || phase == SYNC_CHECKING || phase == SYNC_DOWNLOADING;
}

void sync_start(void) {
    if (sync_busy() || store_leaving()) return;
    s_total = s_done = 0;
    s_checked = s_check_total = 0;
    s_phase = SYNC_WAITING_NET;  // set before notifying, so a second tap cannot start a second transfer
    if (!s_libs || !s_next_lock ||
        (!s_task && xTaskCreatePinnedToCoreWithCaps(sync_task, "amb_sync", TASK_STACK, NULL, 3, &s_task, 0,
                                                  MALLOC_CAP_SPIRAM) != pdPASS)) {
        s_phase = SYNC_FAILED;
        return;
    }
    xTaskNotifyGive(s_task);
}

sync_phase_t sync_phase(void) { return s_phase; }

void sync_check_progress(int *checked, int *total) {
    *checked = s_checked;
    *total = s_check_total;
}

void sync_progress(int *done, int *total) {
    *done = s_done;
    *total = s_total;
}

bool sync_sounds_since(int *seen, lib_t *out, const char *current) {
    // Never block the screen on TF I/O in prepare(). The next tick can collect the snapshot.
    if (s_revision == *seen || xSemaphoreTake(s_next_lock, 0) != pdTRUE) return false;
    // A picture is being replaced, but the current track is verified and still playing.
    // Keep the previous screen until this sound is complete or the repair ends.
    if (current && s_phase == SYNC_DOWNLOADING && !lib_find(&s_libs->next, current)) {
        const lib_sound_t *sound = lib_find(&s_libs->want, current);
        if (sound && !(s_libs->repair[sound - s_libs->want.sounds] & (1u << LIB_PART_AUDIO))) {
            xSemaphoreGive(s_next_lock);
            return false;
        }
    }
    *out = s_libs->next;
    *seen = s_revision;
    xSemaphoreGive(s_next_lock);
    return true;
}
