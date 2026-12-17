#include "ui.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "board.h"
#include "builtin.h"
#include "esp_jpeg_dec.h"
#include "esp_heap_caps.h"
#include "esp_timer.h"
#include "library.h"
#include "player.h"
#include "session.h"
#include "store.h"
#include "sync.h"
#include "yaykit_app.h"
#include "yaykit_ui.h"
#include "yk_hint.h"
#include "yk_rim.h"
#include "yk_round.h"

#define DIM_AFTER_US (60LL * 1000 * 1000)  // no touch or key for a minute: the screen dims (it stays on while it plays)
#define DIAL_SHOW_US (1200LL * 1000)       // the dial stays on the rim after the finger has left
#define FADE_MS 2000                        // the sound fades out over this before Yay
#define LEAVE_GRACE_US (500LL * 1000)       // ... and at most this long after the fade is due
#define SLOP 16                             // px a finger may wander and still be a tap
#define PILL_SHOW_US (3000LL * 1000)        // the time shows this long after a tap (or when the sound starts)
#define WARN_MS (60LL * 1000)               // a minute before the end the rim flashes once
#define FADE_BEFORE_MS (30LL * 1000)        // the sound fades over the last half minute
#define CLOCK_OK 1735689600                 // 2025-01-01: an earlier time means the clock was never set

typedef enum { PAGE_BROWSE = 0, PAGE_PLAYING } page_t;

static bool s_english;
static lv_obj_t *s_browse, *s_playing;
static lv_obj_t *s_name_browse, *s_detail, *s_status;
static lv_obj_t *s_img_browse, *s_img_playing;
static yk_rim_t *s_rim;
static lv_obj_t *s_download;
static lv_obj_t *s_time_pill, *s_time_text;  // the time, for a moment on the playing page
static int64_t s_pill_until_us;
static bool s_alerted;                       // the rim has flashed for the last minute
static bool s_fading;                        // the sound is fading over the last half minute

static lib_t *s_lib;              // playable extras on the card (PSRAM); built-ins come first in sound_at()
static int s_saved_step = -1;     // the duration and the sound NVS holds (save_choice() writes only a change)
static char s_saved_id[LIB_ID_MAX];
static int s_index;               // the sound selected on the browse page
static int s_step;                // the duration's dial step (AMB_DURATION_*)
static float s_dial_deg;          // the finger's angle on the rim at the last move
static float s_dial_residue;      // the turn since the last step, in degrees
static page_t s_page = PAGE_BROWSE;
static int64_t s_start_us;        // when the timer started; 0 when not playing
static int64_t s_last_played_us;  // how long the last playing lasted
static int s_total_min;           // the timer of the playing page
static bool s_leaving;            // the timer ran out: fading, then Yay
static int64_t s_leave_due_us;
static bool s_going_home;
static bool s_sleeping;           // the side key put the screen off on the browse page
static bool s_dimmed;
static int64_t s_activity_us;
static int64_t s_dial_until_us;
static sync_phase_t s_phase_seen = (sync_phase_t)-1;
static int s_sounds_seen;         // revision of the last snapshot of the card
static volatile bool s_key_flag, s_download_flag, s_next_flag;
static yk_rim_mode_t s_rim_mode = YK_RIM_OFF;
static int s_rim_value = -1;

static struct {
    bool active, moved, gestured, dialing;
    int x, y;
} s_press;

static const char *T(const char *zh, const char *en) { return s_english ? en : zh; }

static int64_t now_us(void) { return esp_timer_get_time(); }

static const char *sound_name(const lib_sound_t *s) { return s_english ? s->en : s->zh; }

static const lib_sound_t *selected(void) { return sound_at(s_lib, s_index); }

#define PREVIEW_PX 200     // the browse page's picture, a square in the middle of the glass
#define PIC_TOP 40         // the browse picture's top edge

typedef struct {
    lv_image_dsc_t dsc;
    uint8_t *pixels;       // PSRAM; NULL when there is no picture
} pic_t;

static pic_t s_preview, s_full;

static void pic_free(pic_t *p) {
    free(p->pixels);
    memset(p, 0, sizeof(*p));
}

/** The embedded pictures are baseline JPEGs. Decode only the one being shown, directly to RGB565 in PSRAM. */
static bool pic_builtin(pic_t *p, const builtin_file_t *file, int side) {
    jpeg_dec_config_t cfg = DEFAULT_JPEG_DEC_CONFIG();
    cfg.output_type = JPEG_PIXEL_FORMAT_RGB565_LE;
    jpeg_dec_handle_t dec;
    if (jpeg_dec_open(&cfg, &dec) != JPEG_ERR_OK) return false;
    jpeg_dec_io_t io = {.inbuf = (uint8_t *)file->start, .inbuf_len = file->end - file->start};
    jpeg_dec_header_info_t info;
    if (jpeg_dec_parse_header(dec, &io, &info) == JPEG_ERR_OK && info.width == side && info.height == side) {
        io.outbuf = p->pixels = heap_caps_aligned_alloc(16, side * side * 2, MALLOC_CAP_SPIRAM);
    }
    const bool ok = io.outbuf && jpeg_dec_process(dec, &io) == JPEG_ERR_OK;
    jpeg_dec_close(dec);
    return ok;
}

/** R2 and the card keep their existing LVGL RGB565 format. */
static bool pic_card(pic_t *p, const char *id, lib_part_t part, int side) {
    char path[160];
    if (!store_sound_path(id, part, false, path, sizeof(path))) return false;
    FILE *f = fopen(path, "rb");
    if (!f) return false;
    uint8_t hd[12];
    const size_t bytes = side * side * 2;
    bool ok = fread(hd, 1, sizeof(hd), f) == sizeof(hd) && hd[0] == LV_IMAGE_HEADER_MAGIC &&
              hd[1] == LV_COLOR_FORMAT_RGB565 && hd[2] == 0 && hd[3] == 0 &&
              (hd[4] | hd[5] << 8) == side && (hd[6] | hd[7] << 8) == side && (hd[8] | hd[9] << 8) == side * 2;
    if (ok) {
        p->pixels = heap_caps_malloc(bytes, MALLOC_CAP_SPIRAM);
        ok = p->pixels && fread(p->pixels, 1, bytes, f) == bytes;
    }
    fclose(f);
    return ok;
}

static void show_picture(lv_obj_t *image, pic_t *p, lib_part_t part) {
    lv_image_set_src(image, NULL);
    pic_free(p);
    const char *id = selected()->id;
    const int side = part == LIB_PART_PREVIEW ? PREVIEW_PX : YK_R_EDGE * 2;
    const builtin_file_t *file = builtin_file(id, part);
    const bool ok = file ? pic_builtin(p, file, side) : pic_card(p, id, part, side);
    lv_obj_set_hidden(image, !ok);
    if (!ok) {
        pic_free(p);
        return;
    }
    p->dsc.header.magic = LV_IMAGE_HEADER_MAGIC;
    p->dsc.header.cf = LV_COLOR_FORMAT_RGB565;
    p->dsc.header.flags = 0;
    p->dsc.header.w = p->dsc.header.h = side;
    p->dsc.header.stride = side * 2;
    p->dsc.data_size = side * side * 2;
    p->dsc.data = p->pixels;
    lv_image_set_src(image, &p->dsc);
}

/** Preserve the current choice across a refresh, falling back to the first built-in if it disappeared. */
static bool reselect(const char *id) {
    for (int i = 0; i < ui_sound_count(); i++) {
        if (!strcmp(sound_at(s_lib, i)->id, id)) {
            s_index = i;
            return true;
        }
    }
    s_index = 0;
    return false;
}

static void preview(void) {
    show_picture(s_img_browse, &s_preview, LIB_PART_PREVIEW);
    player_play(selected()->id);
}

static void refresh_status(void) {
    const sync_phase_t phase = sync_phase();
    s_phase_seen = phase;
    const char *hint = "";
    const char *action = T("下载更多", "Download more");
    char progress[48];
    switch (phase) {
        case SYNC_PARTIAL:
            action = T("继续下载", "Resume");
            break;
        case SYNC_WAITING_NET:
            action = T("正在连接", "Connecting");
            break;
        case SYNC_CHECKING: {
            int checked, total;
            sync_check_progress(&checked, &total);
            action = T("正在检查", "Checking");
            if (total) {
                snprintf(progress, sizeof(progress), "%s %d/%d", action, checked, total);
                action = progress;
            }
            break;
        }
        case SYNC_DOWNLOADING: {
            int done, total;
            sync_progress(&done, &total);
            snprintf(progress, sizeof(progress), s_english ? "Saved %d/%d" : "已下载 %d/%d", done, total);
            action = progress;
            hint = T("下载较久，建议睡前开启", "Best left on overnight");
            break;
        }
        case SYNC_DONE:
            action = T("检查更新", "Check updates");
            hint = T("声音已备齐", "All sounds saved");
            break;
        case SYNC_NO_STORAGE:
            hint = T("请插入可用的 TF 卡", "Insert an SD card");
            action = T("重试", "Retry");
            break;
        case SYNC_NO_NETWORK:
            hint = T("请检查 Wi-Fi 连接", "Check Wi-Fi");
            action = T("重试", "Retry");
            break;
        case SYNC_FAILED:
            hint = T("下载未完成", "Download incomplete");
            action = T("重试", "Retry");
            break;
        case SYNC_IDLE:
            break;
    }
    lv_obj_t *label = lv_obj_get_child(s_download, 0);
    if (strcmp(lv_label_get_text(label), action)) lv_label_set_text(label, action);
    if (strcmp(lv_label_get_text(s_status), hint)) lv_label_set_text(s_status, hint);
}

static void refresh(void) {
    lv_label_set_text(s_name_browse, sound_name(selected()));
    char text[80];
    snprintf(text, sizeof(text), s_english ? "%d min · Turn rim to adjust" : "%d 分钟 · 转动外圈调整",
             amb_duration_minutes(s_step));
    lv_label_set_text(s_detail, text);
    refresh_status();
}

static void show_page(void) {
    const bool browse = s_page == PAGE_BROWSE;
    if (browse) {
        lv_obj_set_hidden(s_browse, false);
        lv_obj_set_hidden(s_playing, true);
    } else {
        lv_obj_set_hidden(s_browse, true);
        lv_obj_set_hidden(s_playing, false);
    }
    refresh();
}

static void note_activity(void) {
    s_activity_us = now_us();
    if (s_dimmed && !s_sleeping) {
        board_brightness_set(yk_app_brightness());
        s_dimmed = false;
    }
}

static void on_download(lv_event_t *e) {
    (void)e;
    if (s_sleeping || s_leaving || s_page != PAGE_BROWSE || sync_busy()) return;
    note_activity();
    sync_start();
    refresh_status();
}

static void show_end_time(void);

/** The sound and the duration the person chose, kept in NVS for the next open. Written when a sound starts playing
 *  and when the app is left, never on each swipe or turn of the dial (review rule F-06), and only what changed. */
static void save_choice(void) {
    if (s_step != s_saved_step) {
        store_save_duration(s_step);
        s_saved_step = s_step;
    }
    if (s_lib && strcmp(selected()->id, s_saved_id)) {
        store_save_last_sound(selected()->id);
        snprintf(s_saved_id, sizeof(s_saved_id), "%s", selected()->id);
    }
}

static void enter_playing(void) {
    show_picture(s_img_playing, &s_full, LIB_PART_IMAGE);
    s_total_min = amb_duration_minutes(s_step);
    s_start_us = now_us();
    s_leaving = false;
    s_alerted = s_fading = false;
    s_page = PAGE_PLAYING;
    if (!player_playing(selected()->id)) player_play(selected()->id);
    save_choice();
    show_page();
    show_end_time();
}

/** Shows a short line on the playing page for a moment. */
static void show_pill(const char *text) {
    lv_label_set_text(s_time_text, text);
    lv_obj_set_hidden(s_time_pill, false);
    s_pill_until_us = now_us() + PILL_SHOW_US;
}

/** The time left while it plays: "12 min left" (rounded up). */
static void show_time_left(void) {
    if (!s_start_us) return;
    const int64_t left = amb_remaining_ms(s_start_us, now_us(), (int64_t)s_total_min * 60 * 1000);
    char text[48];
    snprintf(text, sizeof(text), s_english ? "%d min left" : "还剩 %d 分钟", (int)((left + 59999) / 60000));
    show_pill(text);
}

/** The end time when the sound starts: "Ends 10:42". Only when the clock is set (it is not, until the network has set it). */
static void show_end_time(void) {
    const time_t now = time(NULL);
    if (now < CLOCK_OK) return;
    const time_t end = now + (time_t)s_total_min * 60;
    struct tm tm;
    localtime_r(&end, &tm);
    char hm[8], text[48];
    strftime(hm, sizeof(hm), "%H:%M", &tm);
    snprintf(text, sizeof(text), s_english ? "Ends %s" : "%s 结束", hm);
    show_pill(text);
}

/** Back to the browse page: the sound goes on as the preview. */
static void back_to_browse(void) {
    if (s_start_us) s_last_played_us = now_us() - s_start_us;
    s_start_us = 0;
    s_leaving = false;
    s_page = PAGE_BROWSE;
    lv_image_set_src(s_img_playing, NULL);  // the playing picture goes before its memory does
    pic_free(&s_full);
    preview();
    show_page();
}

static void change_sound(int step) {
    if (s_page != PAGE_BROWSE) return;
    s_index = amb_next_index(s_index, ui_sound_count(), step);
    preview();
    refresh();
}

static bool on_dial(int x, int y) {
    const int dx = x - YK_CX, dy = y - YK_CY, r = YK_R_EDGE - YK_DIAL_TOUCH;
    return dx * dx + dy * dy >= r * r;
}

/** The angle of a point on the rim, clockwise from 12 o'clock. */
static float rim_angle(int x, int y) {
    const float deg = atan2f((float)(x - YK_CX), (float)(YK_CY - y)) * 57.29578f;
    return deg < 0 ? deg + 360.0f : deg;
}

/** The finger moved on the rim: the dial follows the turn (it does not jump to where the finger is). */
static void dial_to(int x, int y) {
    const float angle = rim_angle(x, y);
    const int step = amb_dial_turn(s_step, &s_dial_residue, s_dial_deg, angle, AMB_DURATION_COUNT);
    s_dial_deg = angle;
    if (step == s_step) return;
    s_step = step;
    refresh();
}

static void on_tap(void) {
    if (s_page == PAGE_BROWSE) enter_playing();
    else show_time_left();  // while it plays a tap shows the time left; the side key stops it
}

/** Touches on the glass: a tap starts playing, or shows the time left while it plays; a swipe on the browse page changes
 *  the sound; the rim's dial sets the duration while the finger is on it. A touch never wakes a screen the side key put off. */
static void on_touch(lv_event_t *e) {
    const lv_event_code_t code = lv_event_get_code(e);
    lv_indev_t *in = lv_indev_active();
    lv_point_t pt = {0, 0};
    if (in) lv_indev_get_point(in, &pt);
    if (code == LV_EVENT_PRESSED) {
        note_activity();
        if (s_sleeping || s_leaving) return;
        s_press.active = true;
        s_press.moved = s_press.gestured = false;
        s_press.x = pt.x;
        s_press.y = pt.y;
        s_press.dialing = s_page == PAGE_BROWSE && on_dial(pt.x, pt.y);
        if (s_press.dialing) {
            s_dial_deg = rim_angle(pt.x, pt.y);  // the turn is counted from here
            s_dial_residue = 0;
            s_dial_until_us = now_us() + DIAL_SHOW_US;
        }
    } else if (code == LV_EVENT_PRESSING) {
        if (!s_press.active) return;
        const int dx = pt.x - s_press.x, dy = pt.y - s_press.y;
        if (dx * dx + dy * dy > SLOP * SLOP) s_press.moved = true;
        if (s_press.dialing) dial_to(pt.x, pt.y);
    } else if (code == LV_EVENT_GESTURE) {
        if (!s_press.active || s_press.dialing || s_sleeping) return;
        const lv_dir_t dir = in ? lv_indev_get_gesture_dir(in) : LV_DIR_NONE;
        // Down from the top edge is the system's pull-down; up and down do nothing here.
        if (dir == LV_DIR_LEFT) change_sound(1);
        else if (dir == LV_DIR_RIGHT) change_sound(-1);
        s_press.gestured = true;
    } else if (code == LV_EVENT_RELEASED) {
        if (!s_press.active) return;
        s_press.active = false;
        if (s_press.dialing) {
            s_press.dialing = false;
            s_dial_until_us = now_us() + DIAL_SHOW_US;
            refresh();
            return;
        }
        if (!s_press.moved && !s_press.gestured) on_tap();
    }
}

/** The rim (spec 5): the dial while it is turned, the countdown while playing, the sync's progress, else quiet. */
static void apply_rim(void) {
    const int64_t now = now_us();
    yk_rim_mode_t mode = YK_RIM_OFF;
    int value = 0;
    if (s_leaving) {
        mode = YK_RIM_DONE;
    } else if (s_page == PAGE_BROWSE && (s_press.dialing || now < s_dial_until_us)) {
        mode = YK_RIM_DIAL;
        value = s_step + 1;
    } else if (s_page == PAGE_PLAYING && s_start_us) {
        const int64_t total_ms = (int64_t)s_total_min * 60 * 1000;
        const int64_t left = amb_remaining_ms(s_start_us, now, total_ms);
        mode = YK_RIM_COUNTDOWN;
        value = (int)(left * 1000 / total_ms);
    } else if (sync_phase() == SYNC_DOWNLOADING) {
        int done = 0, total = 1;
        sync_progress(&done, &total);
        mode = YK_RIM_PROGRESS;
        value = total > 0 ? done * 1000 / total : 0;
    } else if (s_page == PAGE_BROWSE) {
        // On the browse page the rim always shows the duration, so it is clear where to set it.
        mode = YK_RIM_DIAL;
        value = s_step + 1;
    }
    if (mode != s_rim_mode) {
        yk_rim_set(s_rim, mode, mode == YK_RIM_DIAL ? &(yk_rim_opts_t){.ticks = AMB_DURATION_COUNT} : NULL);
        s_rim_mode = mode;
        s_rim_value = -1;
    }
    if (mode != YK_RIM_OFF && mode != YK_RIM_DONE && value != s_rim_value) {
        yk_rim_value(s_rim, value);
        s_rim_value = value;
    }
}

static void on_side_key(void) {
    note_activity();
    if (s_leaving) return;
    if (s_sleeping) {
        s_sleeping = false;
        board_display_wake(-1);
        return;
    }
    if (s_page == PAGE_PLAYING) {
        back_to_browse();
        return;
    }
    s_sleeping = true;
    board_display_sleep();
}

/** Take each verified sound as it arrives. A new list must not restart the preview or the timer. */
static void watch_sync(void) {
    char id[LIB_ID_MAX];
    strcpy(id, selected()->id);
    const bool was_downloading = s_phase_seen == SYNC_DOWNLOADING;
    if (sync_sounds_since(&s_sounds_seen, s_lib, id)) {
        if (!reselect(id)) {
            if (s_page == PAGE_BROWSE) preview();
            else back_to_browse();
        }
        refresh();
    }
    const sync_phase_t phase = sync_phase();
    // A repaired image can have the same ID and size. Refresh pixels without restarting playback.
    if (was_downloading && (phase == SYNC_DONE || phase == SYNC_FAILED) && !builtin_file(selected()->id, LIB_PART_AUDIO)) {
        if (s_page == PAGE_BROWSE) show_picture(s_img_browse, &s_preview, LIB_PART_PREVIEW);
        else show_picture(s_img_playing, &s_full, LIB_PART_IMAGE);
    }
    if (phase != s_phase_seen || phase == SYNC_CHECKING || phase == SYNC_DOWNLOADING) {
        refresh_status();
    }
}

/** LVGL timer, every 250 ms, with the board lock held. */
static void tick(lv_timer_t *timer) {
    (void)timer;
    const int64_t now = now_us();
    // The app ring (a double press) draws on this screen: wake it if a short press had put it out, or the ring opens dark.
    if (s_sleeping && yk_apps_is_open()) {
        s_sleeping = false;
        board_display_wake(-1);
        note_activity();
    }
    if (s_key_flag) {
        s_key_flag = false;
        on_side_key();
    }
    if (s_download_flag) {
        s_download_flag = false;
        on_download(NULL);
    }
    if (s_next_flag) {
        s_next_flag = false;
        if (!s_sleeping && !s_leaving && s_page == PAGE_BROWSE) {
            note_activity();
            change_sound(1);
        }
    }
    watch_sync();

    if (s_pill_until_us && now >= s_pill_until_us) {
        s_pill_until_us = 0;
        lv_obj_set_hidden(s_time_pill, true);
    }
    if (s_page == PAGE_PLAYING && s_start_us && !s_leaving) {
        // No time on screen while it plays: the rim shows how far it has got, and the time comes for a moment on a tap.
        const int64_t left = amb_remaining_ms(s_start_us, now, (int64_t)s_total_min * 60 * 1000);
        if (!s_alerted && left <= WARN_MS) {
            s_alerted = true;
            yk_rim_set(s_rim, YK_RIM_ALERT, NULL);  // one flash; the countdown goes on after it
        }
        if (!s_fading && left <= FADE_BEFORE_MS) {
            s_fading = true;
            player_fade_out((int)FADE_BEFORE_MS);  // the sound goes quiet over the last half minute
        }
        if (left == 0) {
            // The timer ran out: the sound is quiet already (or fades now), then the app goes back to Yay.
            s_last_played_us = now - s_start_us;
            s_start_us = 0;
            s_leaving = true;
            s_leave_due_us = now + (s_fading ? 0 : (int64_t)FADE_MS * 1000) + LEAVE_GRACE_US;
            if (!s_fading) player_fade_out(FADE_MS);
        }
    }
    if (s_leaving && !s_going_home && (!player_busy() || now >= s_leave_due_us)) {
        s_going_home = true;
        yk_return_home();
    }

    if (!s_sleeping && !s_dimmed && !s_leaving && now - s_activity_us > DIM_AFTER_US) {
        board_brightness_set(YK_DIM_PERCENT);
        s_dimmed = true;
    }
    apply_rim();
}

void ui_build(lv_obj_t *screen, bool english) {
    s_english = english;
    // Beijing time for now: the device keeps UTC, and the app does not know the phone's time zone yet.
    setenv("TZ", "CST-8", 1);
    tzset();
    yk_ui_set_english(english);
    lv_obj_set_scrollable(screen, false);
    lv_obj_set_style_bg_color(screen, lv_color_hex(YK_PAPER), 0);
    lv_obj_add_event_cb(screen, on_touch, LV_EVENT_ALL, NULL);

    s_browse = lv_obj_create(screen);
    s_playing = lv_obj_create(screen);
    lv_obj_t *groups[] = {s_browse, s_playing};
    for (size_t i = 0; i < sizeof(groups) / sizeof(groups[0]); i++) {
        // A transparent page over the whole glass: it only holds its labels, and touches reach the screen.
        lv_obj_set_size(groups[i], YK_R_EDGE * 2, YK_R_EDGE * 2);
        lv_obj_set_style_bg_opa(groups[i], LV_OPA_TRANSP, 0);
        lv_obj_set_style_border_width(groups[i], 0, 0);
        lv_obj_set_style_pad_all(groups[i], 0, 0);
        lv_obj_set_clickable(groups[i], false);
        lv_obj_set_scrollable(groups[i], false);
    }

    // Browse: the picture, sound name, timer and a separate download button.
    s_img_browse = lv_image_create(s_browse);
    lv_obj_set_pos(s_img_browse, YK_CX - PREVIEW_PX / 2, PIC_TOP);
    lv_obj_set_hidden(s_img_browse, true);
    // The preview's corners are black (outside its circle): clip it to the circle, so only the picture shows.
    lv_obj_set_style_radius(s_img_browse, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_clip_corner(s_img_browse, true, 0);
    s_name_browse = yk_ui_label(s_browse, "", 43, 244, 380, YK_SIZE_HEADING, YK_INK);
    s_detail = yk_ui_label(s_browse, "", 63, 277, 340, YK_SIZE_STATUS, YK_INK2);
    s_status = yk_ui_label(s_browse, "", 63, 303, 340, YK_SIZE_STATUS, YK_SAGE_TEXT);
    s_download = yk_ui_button(s_browse, "", YK_CX - 100, 332, 200, YK_TOUCH_MIN_H, on_download, NULL, YK_PANEL);

    // Playing: only the sound's picture over the whole glass, no words (the rim shows how much time is left).
    s_img_playing = lv_image_create(s_playing);
    lv_obj_set_pos(s_img_playing, 0, 0);
    lv_obj_set_hidden(s_img_playing, true);
    // The time, for a moment (hidden until a tap, or until the sound starts): a dark pill, so it reads on any picture.
    s_time_pill = lv_obj_create(s_playing);
    lv_obj_set_size(s_time_pill, 220, 40);
    lv_obj_set_pos(s_time_pill, YK_CX - 110, 372);
    lv_obj_set_style_radius(s_time_pill, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_color(s_time_pill, lv_color_black(), 0);
    lv_obj_set_style_bg_opa(s_time_pill, LV_OPA_60, 0);
    lv_obj_set_style_border_width(s_time_pill, 0, 0);
    lv_obj_set_style_pad_all(s_time_pill, 0, 0);
    lv_obj_set_clickable(s_time_pill, false);
    lv_obj_set_scrollable(s_time_pill, false);
    lv_obj_set_hidden(s_time_pill, true);
    s_time_text = yk_ui_label(s_time_pill, "", 0, (40 - 27) / 2, 220, YK_SIZE_STATUS, YK_INK);

    // The kit puts the rim behind its siblings. Keep the countdown above the full-screen picture.
    s_rim = yk_rim_create(screen);
    lv_obj_move_to_index(yk_rim_obj(s_rim), -1);

    s_lib = heap_caps_calloc(1, sizeof(*s_lib), MALLOC_CAP_SPIRAM);
    ESP_ERROR_CHECK(s_lib ? ESP_OK : ESP_ERR_NO_MEM);
    s_step = s_saved_step = store_duration();
    sync_sounds_since(&s_sounds_seen, s_lib, NULL);
    if (store_last_sound(s_saved_id, sizeof(s_saved_id))) reselect(s_saved_id);
    s_page = PAGE_BROWSE;
    s_activity_us = now_us();
    show_page();
    if (yk_hint_should(YK_HINT_APPS)) yk_hint_show(screen, YK_HINT_APPS, NULL);
    player_start();
    preview();
    lv_timer_create(tick, 250, NULL);
}

void ui_side_key_tap(void) { s_key_flag = true; }
void ui_download(void) { s_download_flag = true; }
void ui_next(void) { s_next_flag = true; }

void ui_leave(void) {
    player_stop();
    if (s_start_us) s_last_played_us = now_us() - s_start_us;
    s_start_us = 0;
    save_choice();
}

int ui_played_minutes(void) { return (int)((s_last_played_us + 30LL * 1000 * 1000) / (60LL * 1000 * 1000)); }

int ui_sound_count(void) { return builtin_count() + (s_lib ? s_lib->count : 0); }
