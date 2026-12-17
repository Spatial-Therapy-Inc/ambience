#include "player.h"

#include <stdio.h>
#include <string.h>

#include "builtin.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "ogg_opus.h"
#include "store.h"
#include "yaykit_speak.h"

static const char *TAG = "ambience";
#define TASK_STACK 8192
#define WAIT_MS 100  // how long one packet may wait for room in the speaker's buffer, then the track looks again

typedef struct {
    char id[LIB_ID_MAX];
    uint32_t gen;  // the generation it was asked in: a request older than the current one is dropped
} request_t;

static SemaphoreHandle_t s_lock;
static QueueHandle_t s_queue;  // one slot: the newest request wins, a swipe never queues up old sounds

// Everything below is guarded by s_lock.
static uint32_t s_gen;            // bumped by every play and stop: a track of an older generation ends
static bool s_running;            // the feeder is inside a track
static char s_id[LIB_ID_MAX];    // the track running or asked for
static int64_t s_fade_start_us;   // 0: not fading
static int64_t s_fade_end_us;

static bool still(uint32_t gen) {
    xSemaphoreTake(s_lock, portMAX_DELAY);
    const bool ok = gen == s_gen;
    xSemaphoreGive(s_lock);
    return ok;
}

/** The volume for this moment of a fade (0..saved), or `saved` when not fading. Sets *done when the fade is over. */
static int fade_level(int saved, bool *done) {
    xSemaphoreTake(s_lock, portMAX_DELAY);
    const int64_t start = s_fade_start_us, end = s_fade_end_us;
    xSemaphoreGive(s_lock);
    *done = false;
    if (!end) return saved;
    const int64_t now = esp_timer_get_time();
    if (now >= end) {
        *done = true;
        return 0;
    }
    return (int)(saved * (end - now) / (end - start));
}

/** Plays one file to the end of the generation. */
static void play_track(const request_t *req, uint8_t *packet) {
    const builtin_file_t *audio = builtin_file(req->id, LIB_PART_AUDIO);
    char path[160];
    FILE *f = NULL;
    if (audio) {
        // The read-only stream uses the same Ogg reader, rewind and fade as a card track.
        f = fmemopen((void *)audio->start, audio->end - audio->start, "rb");
    } else if (store_sound_path(req->id, LIB_PART_AUDIO, false, path, sizeof(path))) {
        f = fopen(path, "rb");
    }
    if (!f) {
        ESP_LOGW(TAG, "no sound file to play");
        return;
    }
    ogg_t o;
    if (!ogg_begin(&o, f)) {
        ESP_LOGW(TAG, "sound file is not Ogg Opus");
        fclose(f);
        return;
    }
    const int saved = yk_speak_get_volume();
    if (yk_speak_begin() != ESP_OK) {
        fclose(f);
        return;
    }
    xSemaphoreTake(s_lock, portMAX_DELAY);
    s_running = true;
    xSemaphoreGive(s_lock);

    while (still(req->gen)) {
        bool done = false;
        yk_speak_volume(fade_level(saved, &done));
        if (done) break;
        const int n = ogg_next(&o, packet, OGG_PACKET_MAX);
        if (n < 0) {
            ESP_LOGW(TAG, "sound file broken");
            break;
        }
        if (n == 0) {  // the end: the loop starts again from the top
            if (!ogg_rewind(&o)) break;
            continue;
        }
        esp_err_t err = ESP_ERR_TIMEOUT;
        while (err == ESP_ERR_TIMEOUT && still(req->gen)) err = yk_speak_opus_wait(packet, (size_t)n, WAIT_MS);
        if (err != ESP_OK && err != ESP_ERR_TIMEOUT) break;
    }
    yk_speak_stop();
    yk_speak_volume(saved);
    fclose(f);
}

static void feeder(void *arg) {
    (void)arg;
    static uint8_t packet[OGG_PACKET_MAX];  // static: the task's stack is for TLS and the file's reader
    request_t req;
    for (;;) {
        xQueueReceive(s_queue, &req, portMAX_DELAY);
        if (!still(req.gen)) continue;  // asked for, then replaced before it started
        play_track(&req, packet);
        // This task runs one track at a time, so the next one has not started: the track is over, whatever ended it.
        xSemaphoreTake(s_lock, portMAX_DELAY);
        s_running = false;
        s_fade_start_us = s_fade_end_us = 0;
        xSemaphoreGive(s_lock);
    }
}

void player_start(void) {
    if (s_lock) return;
    s_lock = xSemaphoreCreateMutex();
    s_queue = xQueueCreate(1, sizeof(request_t));
    if (!s_lock || !s_queue) {
        ESP_LOGE(TAG, "no player");
        return;
    }
    if (xTaskCreatePinnedToCoreWithCaps(feeder, "amb_play", TASK_STACK, NULL, 5, NULL, 0, MALLOC_CAP_SPIRAM) != pdPASS) {
        ESP_LOGE(TAG, "no player task");
    }
}

void player_play(const char *id) {
    request_t req;
    memset(&req, 0, sizeof(req));
    snprintf(req.id, sizeof(req.id), "%s", id);
    xSemaphoreTake(s_lock, portMAX_DELAY);
    req.gen = ++s_gen;
    strcpy(s_id, req.id);
    s_fade_start_us = s_fade_end_us = 0;
    xSemaphoreGive(s_lock);
    xQueueOverwrite(s_queue, &req);
}

void player_stop(void) {
    xSemaphoreTake(s_lock, portMAX_DELAY);
    s_gen++;
    s_id[0] = '\0';
    s_fade_start_us = s_fade_end_us = 0;
    xSemaphoreGive(s_lock);
}

void player_fade_out(int ms) {
    xSemaphoreTake(s_lock, portMAX_DELAY);
    if (s_running && !s_fade_end_us) {
        s_fade_start_us = esp_timer_get_time();
        s_fade_end_us = s_fade_start_us + (int64_t)ms * 1000;
    }
    xSemaphoreGive(s_lock);
}

bool player_busy(void) {
    xSemaphoreTake(s_lock, portMAX_DELAY);
    const bool busy = s_running;
    xSemaphoreGive(s_lock);
    return busy;
}

bool player_playing(const char *id) {
    xSemaphoreTake(s_lock, portMAX_DELAY);
    const bool yes = s_running && !s_fade_end_us && !strcmp(s_id, id);
    xSemaphoreGive(s_lock);
    return yes;
}
