#include "store.h"

#include <dirent.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "driver/sdmmc_host.h"
#include "esp_log.h"
#include "esp_vfs_fat.h"
#include "manifest.h"
#include "nvs.h"
#include "session.h"

static const char *TAG = "ambience";
#define NS "yk_ambience"  // the app's own NVS namespace (at most 15 characters)
#define LIBRARY_FILE "manifest.json"
#define LIBRARY_TEXT_MAX (32 * 1024)

// The TF card's one data line: CLK, CMD and D0 on these pins (the same board as the Tikpal firmware, where they were
// measured). The S3's defaults are GPIO 2/4/12/13/14/15 and would collide with the screen, the I2C bus and the card's
// own other lines, so every pin is set here, and the unused data lines are left unconnected.
#define TF_PIN_CLK 2
#define TF_PIN_CMD 1
#define TF_PIN_D0  3

static sdmmc_card_t *s_card;  // set while the card is mounted

/** Moves the files of the old card folder (ambience) into AMB_DIR, then removes the old folder when it is empty. */
static void move_old_folder(void) {
    const char *old = AMB_MOUNT "/ambience";
    DIR *d = opendir(old);
    if (!d) return;
    int moved = 0;
    struct dirent *e;
    while ((e = readdir(d)) != NULL) {
        if (e->d_name[0] == '.') continue;
        char from[300], to[300];  // a name can be 255 bytes
        snprintf(from, sizeof(from), "%s/%s", old, e->d_name);
        snprintf(to, sizeof(to), "%s/%s", AMB_DIR, e->d_name);
        struct stat st;
        if (stat(to, &st) == 0) continue;  // the new folder has it already
        if (rename(from, to) == 0) moved++;
    }
    closedir(d);
    if (moved) ESP_LOGI(TAG, "moved %d files from ambience to ambient", moved);
    rmdir(old);  // only goes when empty
}

bool store_mount(void) {
    if (s_card) return store_ready();
    sdmmc_host_t host = SDMMC_HOST_DEFAULT();
    host.flags &= ~(SDMMC_HOST_FLAG_8BIT | SDMMC_HOST_FLAG_4BIT | SDMMC_HOST_FLAG_DDR);  // one line only
    sdmmc_slot_config_t slot = SDMMC_SLOT_CONFIG_DEFAULT();
    slot.width = 1;
    slot.clk = TF_PIN_CLK;
    slot.cmd = TF_PIN_CMD;
    slot.d0 = TF_PIN_D0;
    slot.d1 = slot.d2 = slot.d3 = slot.d4 = slot.d5 = slot.d6 = slot.d7 = GPIO_NUM_NC;
    slot.cd = SDMMC_SLOT_NO_CD;
    slot.wp = SDMMC_SLOT_NO_WP;
    slot.flags |= SDMMC_SLOT_FLAG_INTERNAL_PULLUP;
    const esp_vfs_fat_mount_config_t mount = {.format_if_mount_failed = false, .max_files = 4, .allocation_unit_size = 0};
    sdmmc_card_t *card = NULL;
    const esp_err_t err = esp_vfs_fat_sdmmc_mount(AMB_MOUNT, &host, &slot, &mount, &card);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "no TF card (%s)", esp_err_to_name(err));
        return false;
    }
    s_card = card;
    ESP_LOGI(TAG, "TF card mounted: %u MB", (unsigned)(card->csd.capacity / 2048));  // sectors of 512 bytes
    // The folder used to be called ambience: its files move into ambient (a name already there is left alone), so the
    // sounds already downloaded are kept.
    move_old_folder();
    if (mkdir(AMB_DIR, 0775) != 0 && errno != EEXIST) ESP_LOGW(TAG, "cannot make %s (errno %d)", AMB_DIR, errno);
    return store_ready();
}

bool store_ready(void) {
    struct stat st;
    return stat(AMB_DIR, &st) == 0 && S_ISDIR(st.st_mode);
}

bool store_path(const char *name, char *out, size_t size) {
    const int n = snprintf(out, size, "%s/%s", AMB_DIR, name);
    return n > 0 && (size_t)n < size;
}

bool store_sound_path(const char *id, lib_part_t part, bool partial, char *out, size_t size) {
    char name[LIB_ID_MAX + 24];
    snprintf(name, sizeof(name), "%s%s%s", id, lib_part_suffix(part), partial ? ".part" : "");
    return store_path(name, out, size);
}

void store_load_library(lib_t *out) {
    memset(out, 0, sizeof(*out));
    char path[128];
    if (!store_path(LIBRARY_FILE, path, sizeof(path))) return;
    FILE *f = fopen(path, "rb");
    if (!f) return;
    // A manifest of 25 sounds with three files each is about 12 KB: the buffer comes from PSRAM (malloc takes it there).
    char *text = malloc(LIBRARY_TEXT_MAX);
    const size_t n = text ? fread(text, 1, LIBRARY_TEXT_MAX - 1, f) : 0;
    fclose(f);
    if (!text) {
        ESP_LOGW(TAG, "no memory to read the library");
        return;
    }
    text[n] = '\0';
    if (manifest_parse(text, out) < 0) {
        ESP_LOGW(TAG, "library on the card is not a manifest; starting empty");
        memset(out, 0, sizeof(*out));
    }
    free(text);
}

bool store_save_library(const lib_t *lib) {
    char path[128], tmp[136];
    if (!store_path(LIBRARY_FILE, path, sizeof(path))) return false;
    snprintf(tmp, sizeof(tmp), "%s.tmp", path);
    char *text = manifest_print(lib);
    if (!text) return false;
    // No fsync (fclose() reports a failed write). FAT's rename does not replace a file, so the old one goes first.
    remove(tmp);
    FILE *f = fopen(tmp, "wb");
    if (!f) {
        ESP_LOGW(TAG, "library: cannot write %s (errno %d)", tmp, errno);
        free(text);
        return false;
    }
    const bool written = fputs(text, f) >= 0;
    const bool closed = fclose(f) == 0;
    free(text);
    if (!written || !closed) {
        ESP_LOGW(TAG, "library: write failed (errno %d)", errno);
        return false;
    }
    remove(path);
    if (rename(tmp, path) != 0) {
        ESP_LOGW(TAG, "library: rename failed (errno %d)", errno);
        return false;
    }
    return true;
}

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

bool store_english(void) {
    // Yay keeps the account's locale in its own namespace; only read here.
    char locale[16] = {0};
    bool ok;
    nvs_handle_t h = 0;
    ok = nvs_open("yk_acct", NVS_READONLY, &h) == ESP_OK;
    if (ok) {
        size_t len = sizeof(locale);
        if (nvs_get_str(h, "loc", locale, &len) != ESP_OK) locale[0] = '\0';
        nvs_close(h);
    }
    return locale[0] && strncmp(locale, "zh", 2) != 0;  // nothing kept: the device's default, Chinese
}
