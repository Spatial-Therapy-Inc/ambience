// Ambience (环境音): listen to a sound from the library, then play it for a chosen time and go back to Yay. The order
// of the start-up is the one every extension firmware follows (yaykit/docs/app-guide.md 4): NVS (never erased) ->
// yaykit_app (crash loop guard) -> board -> side key -> Yaykit Link -> screen -> console -> yk_app_ready().
#include <dirent.h>
#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>

#include "board.h"
#include "cjk_font.h"
#include "esp_console.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_system.h"
#include "nvs_flash.h"
#include "player.h"
#include "push.h"
#include "store.h"
#include "sync.h"
#include "ui.h"
#include "yaykit_app.h"
#include "yaykit_key.h"
#include "yaykit_speak.h"
#include "yaykit_link.h"
#include "yaykit_ui.h"
#include "yaykit_wifi.h"

#define APP_SLUG "ambience"
static const char *TAG = "ambience";

/** Through yaykit_app (yk_app_on_key): a short press is ours (the pages decide what it does). A hold is not used, so
 *  the system may ask 「回到主屏幕说？」 as it does for any app without a conversation. */
static bool on_key(const yk_key_event_t *ev, void *ctx) {
    (void)ctx;
    if (ev->type != YK_KEY_TAP) return false;
    ui_side_key_tap();
    return true;
}

/** The sentence the buddy says back at home: how long the sound played. */
static void leave_summary(void) {
    const int minutes = ui_played_minutes();
    if (minutes < 1) return;  // nothing worth a sentence
    const bool english = yk_app_english();
    yk_summary_t summary;
    yk_summary_init(&summary);
    char value[12];
    snprintf(value, sizeof(value), "%d", minutes);
    yk_summary_stat(&summary, value, english ? "minutes" : "分钟");
    char sentence[48];
    snprintf(sentence, sizeof(sentence), english ? "Played ambience for %d minutes" : "环境音播放了 %d 分钟", minutes);
    yk_app_set_result_summary(sentence, &summary, NULL);
}

#define LEAVE_CARD_WAIT_MS 250  // what on_leave gives a write under way on the card; YK_APP_LEAVE_MS is 400

/** Leaving for Tikpal (a double click, yk_return_home): the sound stops, and the buddy hears how long it played; no
 *  write starts on the card any more, and the one under way gets a moment to close its file. Runs in a task of
 *  yaykit_app's, cut after YK_APP_LEAVE_MS (400 ms): keep it to writing. */
static void on_leave(void *ctx) {
    (void)ctx;
    ui_leave();
    leave_summary();
    store_leave(LEAVE_CARD_WAIT_MS);
}

static esp_err_t on_command(const char *name, const cJSON *args, cJSON *reply, const char **code, void *ctx) {
    (void)args;
    (void)ctx;
    yk_app_input();
    esp_err_t err = yk_app_command(name, args, reply, code);  // app.exit, app.recovery, app.status
    if (err != ESP_ERR_NOT_SUPPORTED) return err;
    if (!strcmp(name, "ambience.status")) {
        int done, total;
        sync_progress(&done, &total);
        cJSON_AddNumberToObject(reply, "sounds", ui_sound_count());
        cJSON_AddBoolToObject(reply, "playing", player_busy());
        cJSON_AddBoolToObject(reply, "syncing", sync_busy());
        cJSON_AddNumberToObject(reply, "saved", done);
        cJSON_AddNumberToObject(reply, "total", total);
        return ESP_OK;
    }
    *code = "UNKNOWN_COMMAND";
    return ESP_ERR_NOT_SUPPORTED;
}

static void describe_wifi(cJSON *wifi) {
    cJSON_AddStringToObject(wifi, "state", yk_wifi_state_name());
    int rssi;
    if (yk_wifi_status(NULL, 0, &rssi) == YK_WIFI_CONNECTED && rssi) cJSON_AddNumberToObject(wifi, "rssi", rssi);
}

/** USB shortcuts to the same controls as the browse page. */
static int ambience_cmd(int argc, char **argv) {
    if (argc != 2) return 1;
    if (!strcmp(argv[1], "download")) ui_download();
    else if (!strcmp(argv[1], "next")) ui_next();
    else return 1;
    return 0;
}

static int heap_cmd(int argc, char **argv) {
    (void)argc, (void)argv;
    printf("HEAP internal=%u internal_min=%u psram=%u\n", (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
           (unsigned)heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL),
           (unsigned)heap_caps_get_free_size(MALLOC_CAP_SPIRAM));
    return 0;
}

/** Lists one folder of the card: a line per file, with its size (YK_CARD keeps it in the logs' filter). */
static void list_card_dir(const char *path) {
    DIR *d = opendir(path);
    if (!d) {
        printf("YK_CARD %s: cannot open (errno %d)\n", path, errno);
        return;
    }
    int count = 0;
    struct dirent *e;
    while ((e = readdir(d)) != NULL) {
        if (e->d_name[0] == '.') continue;
        char full[128 + 1 + sizeof(e->d_name)];  // the directory (store_dir) and a name
        snprintf(full, sizeof(full), "%s/%s", path, e->d_name);
        struct stat st;
        printf("YK_CARD %s %ld\n", full, stat(full, &st) == 0 ? (long)st.st_size : -1L);
        count++;
    }
    closedir(d);
    printf("YK_CARD %s: %d entries\n", path, count);
}

static int card_cmd(int argc, char **argv) {
    (void)argc, (void)argv;
    char dir[128];
    if (store_ready() && store_dir(dir, sizeof(dir))) list_card_dir(dir);  // only the app's own folder (review rule F-08)
    else printf("YK_CARD no card\n");
    return 0;
}

static void start_console(void) {
    esp_console_repl_t *repl = NULL;
    esp_console_repl_config_t cfg = ESP_CONSOLE_REPL_CONFIG_DEFAULT();
    cfg.prompt = APP_SLUG ">";
    cfg.task_stack_size = 8192;
    cfg.max_cmdline_length = 1536;  // a sound piece from push_sounds.py: about 1.4 KB in base64
    esp_console_dev_usb_serial_jtag_config_t usb = ESP_CONSOLE_DEV_USB_SERIAL_JTAG_CONFIG_DEFAULT();
    ESP_ERROR_CHECK(esp_console_new_repl_usb_serial_jtag(&usb, &cfg, &repl));
    esp_console_register_help_command();
    ESP_ERROR_CHECK(yk_link_register_console());
    ESP_ERROR_CHECK(yk_app_register_console());
    yk_ui_register_snapshot();
    const esp_console_cmd_t heap = {.command = "heap", .help = "available memory", .func = heap_cmd};
    ESP_ERROR_CHECK(esp_console_cmd_register(&heap));
    const esp_console_cmd_t card = {.command = "card", .help = "files on the TF card", .func = card_cmd};
    ESP_ERROR_CHECK(esp_console_cmd_register(&card));
    const esp_console_cmd_t controls = {.command = "ambience", .help = "download | next", .func = ambience_cmd};
    ESP_ERROR_CHECK(esp_console_cmd_register(&controls));
    push_register();
    ESP_ERROR_CHECK(esp_console_start_repl(repl));
}

void app_main(void) {
    // 1. NVS: never erase it (it is shared with every app and holds the Wi-Fi credentials).
    esp_err_t err = nvs_flash_init();
    if (err != ESP_OK) ESP_LOGE(TAG, "NVS unavailable (%s); running without saved settings", esp_err_to_name(err));
    // 2. yaykit_app first, so that a crash anywhere below counts towards the crash loop guard.
    ESP_ERROR_CHECK(yk_app_start(&(yk_app_config_t){.slug = APP_SLUG, .version = APP_VERSION}));
    yk_app_on_leave(on_leave, NULL);
    // 3. Board and screen (dark until the first frame), then the side key. delay_tap: the first press of a double
    //    click (the app ring) is not a tap; a tap comes 0.45 s after its release.
    if (!board_display_start_opts(&(board_display_opts_t){.start_dark = true})) {
        ESP_LOGE(TAG, "display failed");
        return;
    }
    ESP_ERROR_CHECK(yk_key_init(&(yk_key_config_t){.delay_tap = true}));
    ESP_ERROR_CHECK(yk_app_on_key(on_key, NULL));
    // The speaker: without it the app still browses, and says nothing about the sound.
    if (yk_speak_init_cfg(&(yk_speak_config_t){0}) != ESP_OK) ESP_LOGW(TAG, "no speaker: the sounds stay silent");
    // 4. Yaykit Link: `yk info` and `yk cmd` over USB (BLE stays off until asked for).
    const yk_link_config_t link = {.board = "tikpal-r1", .app_slug = APP_SLUG, .app_version = APP_VERSION,
                                   .wifi = true, .describe_wifi = describe_wifi,
                                   .layout = "yaykit-v1", .idle_seconds = 90, .on_command = on_command};
    ESP_ERROR_CHECK(yk_link_init(&link));
    // 5. No network on launch. The card adds to the built-in sounds when it is available.
    sync_init();

    // 6. The screen; then confirm the image (the bootloader would roll back an app that never gets here).
    board_lock(-1);
    ESP_ERROR_CHECK(cjk_font_init());
    lv_obj_t *screen = lv_obj_create(NULL);
    ui_build(screen, yk_app_english());
    lv_screen_load(screen);
    lv_refr_now(NULL);
    board_brightness_set(yk_app_brightness());  // the device's brightness, set in Yay (P10)
    board_unlock();
    // 7. The console, then yk_app_ready(): its banner tells tools the app is up, so the console must already listen.
    start_console();
    yk_app_ready();
}
