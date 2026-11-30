#include "store.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "manifest.h"
#include "nvs.h"
#include "session.h"
#include "yaykit_tf.h"

static const char *TAG = "ambience";
#define NS "yk_ambience"  // the app's own NVS namespace (at most 15 characters)
#define LIBRARY_FILE "manifest.json"
#define SERVER_FILE "server.json"
#define LIBRARY_TEXT_MAX (32 * 1024)

static bool s_held;  // yk_tf_acquire() said yes: the card stays held while the app runs (the restart lets it go)

// Leaving and the card: a write starts only while the app is not leaving, and store_leave() waits for the ones under
// way. Both under one lock, so no write starts between store_leave()'s flag and its wait.
static portMUX_TYPE s_card_lock = portMUX_INITIALIZER_UNLOCKED;
static volatile bool s_leaving;
static volatile int s_writers;

bool store_write_begin(void) {
    portENTER_CRITICAL(&s_card_lock);
    const bool ok = !s_leaving;
    if (ok) s_writers++;
    portEXIT_CRITICAL(&s_card_lock);
    return ok;
}

void store_write_end(void) {
    portENTER_CRITICAL(&s_card_lock);
    if (s_writers > 0) s_writers--;
    portEXIT_CRITICAL(&s_card_lock);
}

bool store_leaving(void) { return s_leaving; }

void store_leave(int wait_ms) {
    portENTER_CRITICAL(&s_card_lock);
    s_leaving = true;
    portEXIT_CRITICAL(&s_card_lock);
    const int64_t until = esp_timer_get_time() + (int64_t)wait_ms * 1000;
    while (s_writers > 0 && esp_timer_get_time() < until) vTaskDelay(pdMS_TO_TICKS(10));
    if (s_writers > 0) ESP_LOGW(TAG, "leaving with a write to the card still open");
}

bool store_dir(char *out, size_t size) { return yk_tf_path(AMB_SOUNDS, out, size) == ESP_OK; }

bool store_mount(void) {
    if (!s_held) {
        const esp_err_t err = yk_tf_acquire();
        if (err != ESP_OK) {
            ESP_LOGW(TAG, "no TF card (%s)", esp_err_to_name(err));
            return false;
        }
        s_held = true;
        ESP_LOGI(TAG, "TF card held: %s", yk_tf_dir() ? yk_tf_dir() : "?");
    }
    char dir[128];
    if (!store_dir(dir, sizeof(dir))) return false;
    // Only the app's own directory (review rule F-08): sounds an older version kept elsewhere are not touched; the sync
    // downloads what AMB_SOUNDS is missing.
    if (store_write_begin()) {
        if (mkdir(dir, 0775) != 0 && errno != EEXIST) ESP_LOGW(TAG, "cannot make %s (errno %d)", dir, errno);
        store_write_end();
    }
    return store_ready();
}

bool store_ready(void) {
    char dir[128];
    struct stat st;
    return s_held && store_dir(dir, sizeof(dir)) && stat(dir, &st) == 0 && S_ISDIR(st.st_mode);
}

bool store_path(const char *name, char *out, size_t size) {
    char rel[96];
    const int n = snprintf(rel, sizeof(rel), "%s/%s", AMB_SOUNDS, name);
    return n > 0 && (size_t)n < sizeof(rel) && yk_tf_path(rel, out, size) == ESP_OK;
}

bool store_sound_path(const char *id, lib_part_t part, bool partial, char *out, size_t size) {
    char name[LIB_ID_MAX + 24];
    snprintf(name, sizeof(name), "%s%s%s", id, lib_part_suffix(part), partial ? ".part" : "");
    return store_path(name, out, size);
}

/** A library file of the card (the kept sounds, or the server's copy). An empty library when there is none. */
static void load_lib_file(const char *file, lib_t *out) {
    memset(out, 0, sizeof(*out));
    char path[128];
    if (!store_path(file, path, sizeof(path))) return;
    FILE *f = fopen(path, "rb");
    if (!f) return;
    // A manifest of 25 sounds with three files each is about 12 KB: the buffer comes from PSRAM (malloc takes it there).
    char *text = malloc(LIBRARY_TEXT_MAX);
    const size_t n = text ? fread(text, 1, LIBRARY_TEXT_MAX - 1, f) : 0;
    fclose(f);
    if (!text) {
        ESP_LOGW(TAG, "no memory to read %s", file);
        return;
    }
    text[n] = '\0';
    if (manifest_parse(text, out) < 0) {
        ESP_LOGW(TAG, "%s on the card is not a manifest; starting empty", file);
        memset(out, 0, sizeof(*out));
    }
    free(text);
}

/** Writes a library file through a temporary file, so a cut-off write never leaves half a manifest. */
static bool save_lib_file(const char *file, const lib_t *lib) {
    char path[128], tmp[136];
    if (!store_path(file, path, sizeof(path))) return false;
    snprintf(tmp, sizeof(tmp), "%s.tmp", path);
    char *text = manifest_print(lib);
    if (!text) return false;
    if (!store_write_begin()) {  // leaving: the last saved copy stays as it is
        free(text);
        return false;
    }
    // No fsync (fclose() reports a failed write). FAT's rename does not replace a file, so the old one goes first.
    remove(tmp);
    FILE *f = fopen(tmp, "wb");
    bool ok = f != NULL;
    if (!ok) ESP_LOGW(TAG, "%s: cannot write %s (errno %d)", file, tmp, errno);
    if (ok) {
        const bool written = fputs(text, f) >= 0;
        const bool closed = fclose(f) == 0;
        ok = written && closed;
        if (!ok) ESP_LOGW(TAG, "%s: write failed (errno %d)", file, errno);
    }
    if (ok) {
        remove(path);
        ok = rename(tmp, path) == 0;
        if (!ok) ESP_LOGW(TAG, "%s: rename failed (errno %d)", file, errno);
    }
    store_write_end();
    free(text);
    return ok;
}

void store_load_library(lib_t *out) { load_lib_file(LIBRARY_FILE, out); }

bool store_save_library(const lib_t *lib) { return save_lib_file(LIBRARY_FILE, lib); }

void store_load_server(lib_t *out) { load_lib_file(SERVER_FILE, out); }

bool store_save_server(const lib_t *lib) { return save_lib_file(SERVER_FILE, lib); }

/** Opens the app's NVS namespace; *ok false when it cannot be opened (the app then runs without saved settings). */
static nvs_handle_t open_ns(nvs_open_mode_t mode, bool *ok) {
    nvs_handle_t h = 0;
    *ok = nvs_open(NS, mode, &h) == ESP_OK;
    return h;
}

int store_duration(void) {
    bool ok;
    nvs_handle_t h = open_ns(NVS_READONLY, &ok);
    uint8_t index = AMB_DURATION_DEFAULT;
    if (ok) {
        nvs_get_u8(h, "dur", &index);
        nvs_close(h);
    }
    return index < AMB_DURATION_COUNT ? index : AMB_DURATION_DEFAULT;
}

void store_save_duration(int index) {
    bool ok;
    nvs_handle_t h = open_ns(NVS_READWRITE, &ok);
    if (!ok) return;
    nvs_set_u8(h, "dur", (uint8_t)index);
    nvs_commit(h);
    nvs_close(h);
}

bool store_last_sound(char *id, size_t size) {
    id[0] = '\0';
    bool ok;
    nvs_handle_t h = open_ns(NVS_READONLY, &ok);
    if (!ok) return false;
    size_t len = size;
    const bool found = nvs_get_str(h, "last", id, &len) == ESP_OK;
    nvs_close(h);
    if (!found) id[0] = '\0';
    return found;
}

void store_save_last_sound(const char *id) {
    bool ok;
    nvs_handle_t h = open_ns(NVS_READWRITE, &ok);
    if (!ok) return;
    nvs_set_str(h, "last", id);
    nvs_commit(h);
    nvs_close(h);
}

