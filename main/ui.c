#include "ui.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "board.h"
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
#include "yk_notice.h"
#include "yk_rim.h"
#include "yk_round.h"
#include "yk_yay.h"

#define DIM_AFTER_US (60LL * 1000 * 1000)  // no touch or key for a minute: the screen dims (it stays on while it plays)
#define DIAL_SHOW_US (1200LL * 1000)       // the dial stays on the rim after the finger has left
#define FADE_MS 2000                        // the sound fades out over this before Yay
#define LEAVE_GRACE_US (500LL * 1000)       // ... and at most this long after the fade is due
#define SLOP 16                             // px a finger may wander and still be a tap
#define STEP_BTN 48                         // the − and + under the duration: a circle each
#define STEP_BTN_Y 332                      // their centre line
#define STEP_BTN_X 160                      // their centres: this far either side of the middle
#define STEP_HIT 30                         // a touch this close to a button's centre presses it

typedef enum { PAGE_BROWSE = 0, PAGE_PLAYING } page_t;

static bool s_english;
static lv_obj_t *s_browse, *s_playing;
static lv_obj_t *s_name_browse, *s_detail, *s_status;
static lv_obj_t *s_img_browse, *s_img_playing;
static lv_obj_t *s_btn_minus, *s_btn_plus;
static yk_rim_t *s_rim;
static yk_notice_line_t *s_notice;

static lib_t *s_lib;              // what can be played: the card's copy of the library (PSRAM)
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
static char s_status_text[48];
static volatile bool s_key_flag;
static yk_rim_mode_t s_rim_mode = YK_RIM_OFF;
static int s_rim_value = -1;

static struct {
    bool active, moved, gestured, dialing;
    int button;  // -1 or +1 when a − or + was pressed
    int x, y;
} s_press;

static const char *T(const char *zh, const char *en) { return s_english ? en : zh; }

static int64_t now_us(void) { return esp_timer_get_time(); }

static const char *sound_name(const lib_sound_t *s) { return s_english ? s->en : s->zh; }

/** The file of one part of the sound at `index` ("<dir>/<id>.opus", the picture, the preview). */
static bool sound_file(int index, lib_part_t part, char *out, size_t size) {
    if (index < 0 || index >= s_lib->count) return false;
    return store_sound_path(s_lib->sounds[index].id, part, false, out, size);
}

// The pictures: the card's files are LVGL's own RGB565 (a header, then the pixels), read into PSRAM as they are.
#define PREVIEW_PX 200     // the browse page's picture, a square in the middle of the glass
#define PIC_MAX_BYTES (466 * 466 * 2)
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

/** Reads one picture into `p`. False when the file is missing or is not an RGB565 picture of a sane size. */
static bool pic_load(pic_t *p, const char *path) {
    pic_free(p);
    FILE *f = fopen(path, "rb");
    if (!f) return false;
    uint8_t hd[12];
    bool ok = fread(hd, 1, sizeof(hd), f) == sizeof(hd);
    const uint32_t w = hd[4] | (hd[5] << 8), h = hd[6] | (hd[7] << 8), stride = hd[8] | (hd[9] << 8);
    const size_t bytes = (size_t)w * h * 2;
    ok = ok && hd[0] == LV_IMAGE_HEADER_MAGIC && hd[1] == LV_COLOR_FORMAT_RGB565 && hd[2] == 0 && hd[3] == 0 &&
         w > 0 && h > 0 && stride == w * 2 && bytes <= PIC_MAX_BYTES;
    if (ok) {
        p->pixels = heap_caps_malloc(bytes, MALLOC_CAP_SPIRAM);
        ok = p->pixels && fread(p->pixels, 1, bytes, f) == bytes;
    }
    fclose(f);
    if (!ok) {
        pic_free(p);
        return false;
    }
    p->dsc.header.magic = LV_IMAGE_HEADER_MAGIC;
    p->dsc.header.cf = LV_COLOR_FORMAT_RGB565;
    p->dsc.header.flags = 0;
    p->dsc.header.w = w;
    p->dsc.header.h = h;
    p->dsc.header.stride = stride;
    p->dsc.data_size = bytes;
    p->dsc.data = p->pixels;
    return true;
}

/** The browse page's picture: the selected sound's preview (none when the card has no preview for it). */
static void show_browse_picture(void) {
    lv_image_set_src(s_img_browse, NULL);
    char path[160];
    const bool ok = s_lib->count && sound_file(s_index, LIB_PART_PREVIEW, path, sizeof(path)) &&
                    pic_load(&s_preview, path);
    if (ok) lv_image_set_src(s_img_browse, &s_preview.dsc);
    lv_obj_set_hidden(s_img_browse, !ok);
}

/** The playing page's picture: the selected sound's full picture, under the countdown. */
static void show_playing_picture(void) {
    lv_image_set_src(s_img_playing, NULL);
    pic_free(&s_full);
    char path[160];
    const bool ok = sound_file(s_index, LIB_PART_IMAGE, path, sizeof(path)) && pic_load(&s_full, path);
    if (ok) lv_image_set_src(s_img_playing, &s_full.dsc);
    lv_obj_set_hidden(s_img_playing, !ok);
}

static void reload_library(void) {
    store_load_library(s_lib);
    s_index = 0;
    char id[LIB_ID_MAX];
    if (store_last_sound(id, sizeof(id))) {
        for (int i = 0; i < s_lib->count; i++) {
            if (!strcmp(s_lib->sounds[i].id, id)) s_index = i;
        }
    }
}

/** The selected sound on the browse page: its preview picture, and its sound played as the preview. */
static void preview(void) {
    show_browse_picture();
    char path[160];
    if (sound_file(s_index, LIB_PART_AUDIO, path, sizeof(path))) player_play(path);
}

/** The status line under the browse page: what the sync is doing, or what is missing. */
static void refresh_status(void) {
    const sync_phase_t phase = sync_phase();
    char text[sizeof(s_status_text)] = "";
    if (phase == SYNC_NO_STORAGE) {
        snprintf(text, sizeof(text), "%s", T("读不到 TF 卡", "Can't read the TF card"));
    } else if (phase == SYNC_DOWNLOADING) {
        int done = 0, total = 0;
        sync_progress(&done, &total);
        snprintf(text, sizeof(text), s_english ? "Downloading %d of %d" : "正在下载 %d/%d", done, total);
    } else if (phase == SYNC_FAILED || (phase == SYNC_DONE && sync_failures() > 0 && !s_lib->count)) {
        snprintf(text, sizeof(text), "%s", T("下载没成功", "Download failed"));
    } else if (phase == SYNC_DONE && !s_lib->count) {
        snprintf(text, sizeof(text), "%s", T("还没有声音", "No sounds yet"));
    }
    if (strcmp(text, s_status_text)) {
        strcpy(s_status_text, text);
        lv_label_set_text(s_status, text);
    }
}

static void refresh(void) {
    const char *name = s_lib->count ? sound_name(&s_lib->sounds[s_index]) : "";
    lv_label_set_text(s_name_browse, name);
    char detail[64];
    snprintf(detail, sizeof(detail), s_english ? "%d minutes · turn the rim" : "时长 %d 分钟 · 转动外圈调整",
             amb_duration_minutes(s_step));
    lv_label_set_text(s_detail, detail);
    // A − or + that cannot go further is drawn faint.
    lv_obj_set_style_border_color(s_btn_minus, lv_color_hex(s_step > 0 ? YK_INK2 : YK_INK3), 0);
    lv_obj_set_style_border_color(s_btn_plus, lv_color_hex(s_step < AMB_DURATION_COUNT - 1 ? YK_INK2 : YK_INK3), 0);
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
        board_brightness_set(board_pref_brightness());
        s_dimmed = false;
    }
}

static void enter_playing(void) {
    if (!s_lib->count) return;
    char path[160];
    if (!sound_file(s_index, LIB_PART_AUDIO, path, sizeof(path))) return;
    show_playing_picture();
    s_total_min = amb_duration_minutes(s_step);
    s_start_us = now_us();
    s_leaving = false;
    s_page = PAGE_PLAYING;
    if (!player_playing(path)) player_play(path);
    store_save_last_sound(s_lib->sounds[s_index].id);
    show_page();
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
    if (s_page != PAGE_BROWSE || !s_lib->count) return;
    s_index = amb_next_index(s_index, s_lib->count, step);
    store_save_last_sound(s_lib->sounds[s_index].id);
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

/** A − or + on the browse page: one step, saved at once. */
static void nudge_step(int delta) {
    const int step = s_step + delta;
    if (step < 0 || step >= AMB_DURATION_COUNT) return;
    s_step = step;
    store_save_duration(s_step);
    refresh();
}

/** −1 or +1 when (x, y) is on the − or + under the duration, else 0. */
static int step_button_at(int x, int y) {
    if (abs(y - STEP_BTN_Y) > STEP_HIT) return 0;
    if (abs(x - (YK_CX - STEP_BTN_X)) <= STEP_HIT) return -1;
    if (abs(x - (YK_CX + STEP_BTN_X)) <= STEP_HIT) return 1;
    return 0;
}

/** A round − or + on the browse page. Only drawn: the touch is read on the glass (see step_button_at). */
static lv_obj_t *step_button(lv_obj_t *parent, int cx, const char *text) {
    lv_obj_t *o = lv_obj_create(parent);
    lv_obj_set_size(o, STEP_BTN, STEP_BTN);
    lv_obj_set_pos(o, cx - STEP_BTN / 2, STEP_BTN_Y - STEP_BTN / 2);
    lv_obj_set_style_radius(o, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_opa(o, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(o, 2, 0);
    lv_obj_set_style_pad_all(o, 0, 0);
    lv_obj_set_clickable(o, false);
    lv_obj_set_scrollable(o, false);
    yk_ui_label(o, text, 0, (STEP_BTN - 27) / 2, STEP_BTN, YK_SIZE_HEADING, YK_INK);
    return o;
}

static void on_tap(void) {
    if (s_page == PAGE_BROWSE) enter_playing();
    else back_to_browse();
}

/** Touches on the glass: a tap starts or stops playing; a swipe on the browse page changes the sound; the rim's dial
 *  sets the duration while the finger is on it. A touch never wakes a screen the side key put off. */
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
        s_press.button = s_page == PAGE_BROWSE ? step_button_at(pt.x, pt.y) : 0;
        if (s_press.button) nudge_step(s_press.button);
        s_press.dialing = !s_press.button && s_page == PAGE_BROWSE && on_dial(pt.x, pt.y);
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
        if (!s_press.active || s_press.dialing || s_press.button || s_sleeping) return;
        const lv_dir_t dir = in ? lv_indev_get_gesture_dir(in) : LV_DIR_NONE;
        if (dir == LV_DIR_LEFT) change_sound(1);
        else if (dir == LV_DIR_RIGHT) change_sound(-1);
        s_press.gestured = true;
    } else if (code == LV_EVENT_RELEASED) {
        if (!s_press.active) return;
        s_press.active = false;
        if (s_press.button) return;  // a − or + was pressed: it already moved
        if (s_press.dialing) {
            s_dial_until_us = now_us() + DIAL_SHOW_US;
            store_save_duration(s_step);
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
    } else if (s_press.dialing || now < s_dial_until_us) {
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
    } else if (s_page == PAGE_BROWSE && s_lib->count) {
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

/** The sync's news: when it finishes, the sounds are read and the first one is previewed. */
static void watch_sync(void) {
    const sync_phase_t phase = sync_phase();
    if (phase != s_phase_seen) {
        s_phase_seen = phase;
        if (phase == SYNC_DONE) {
            reload_library();
            if (s_page == PAGE_BROWSE && !player_busy()) preview();
        }
        if (phase == SYNC_NO_NET) {
            yk_notice_show(s_notice, YK_NOTICE_OFFLINE, NULL, NULL, NULL, s_english);
        } else {
            yk_notice_show(s_notice, YK_NOTICE_NONE, NULL, NULL, NULL, s_english);
        }
        refresh();
    }
    if (phase == SYNC_DOWNLOADING) refresh_status();
}

/** LVGL timer, every 250 ms, with the board lock held. */
static void tick(lv_timer_t *timer) {
    (void)timer;
    const int64_t now = now_us();
    if (s_key_flag) {
        s_key_flag = false;
        on_side_key();
    }
    watch_sync();

    if (s_page == PAGE_PLAYING && s_start_us && !s_leaving) {
        // No time on screen while it plays: the timer only ends the sound (and the rim shows how far it has got).
        const int64_t left = amb_remaining_ms(s_start_us, now, (int64_t)s_total_min * 60 * 1000);
        if (left == 0) {
            // The timer ran out: the sound fades, then the app goes back to Yay.
            s_last_played_us = now - s_start_us;
            s_start_us = 0;
            s_leaving = true;
            s_leave_due_us = now + (int64_t)FADE_MS * 1000 + LEAVE_GRACE_US;
            player_fade_out(FADE_MS);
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
    yk_ui_set_english(english);
    lv_obj_set_scrollable(screen, false);
    lv_obj_set_style_bg_color(screen, lv_color_hex(YK_PAPER), 0);
    lv_obj_add_event_cb(screen, on_touch, LV_EVENT_ALL, NULL);

    s_rim = yk_rim_create(screen);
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

    // Browse: the sound's picture, the name, the duration, and a line for the sync (or its absence).
    s_img_browse = lv_image_create(s_browse);
    lv_obj_set_pos(s_img_browse, YK_CX - PREVIEW_PX / 2, PIC_TOP);
    lv_obj_set_hidden(s_img_browse, true);
    // The preview's corners are black (outside its circle): clip it to the circle, so only the picture shows.
    lv_obj_set_style_radius(s_img_browse, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_clip_corner(s_img_browse, true, 0);
    s_name_browse = yk_ui_label(s_browse, "", 0, 300, 466, YK_SIZE_HEADING, YK_INK);
    s_detail = yk_ui_label(s_browse, "", 0, 336, 466, YK_SIZE_STATUS, YK_INK2);
    s_status = yk_ui_label(s_browse, "", 0, 366, 466, YK_SIZE_STATUS, YK_INK3);
    s_notice = yk_notice_create(s_browse, 372);
    s_btn_minus = step_button(s_browse, YK_CX - STEP_BTN_X, "-");
    s_btn_plus = step_button(s_browse, YK_CX + STEP_BTN_X, "+");

    // Playing: only the sound's picture over the whole glass, no words (the rim shows how much time is left).
    s_img_playing = lv_image_create(s_playing);
    lv_obj_set_pos(s_img_playing, 0, 0);
    lv_obj_set_hidden(s_img_playing, true);

    s_lib = heap_caps_calloc(1, sizeof(*s_lib), MALLOC_CAP_SPIRAM);
    ESP_ERROR_CHECK(s_lib ? ESP_OK : ESP_ERR_NO_MEM);
    s_step = store_duration();
    reload_library();
    s_page = PAGE_BROWSE;
    s_activity_us = now_us();
    show_page();
    if (yk_hint_should(YK_HINT_APPS)) yk_hint_show(screen, YK_HINT_APPS, NULL);
    player_start();
    preview();
    lv_timer_create(tick, 250, NULL);
}

void ui_side_key_tap(void) { s_key_flag = true; }

void ui_leave(void) {
    player_stop();
    if (s_start_us) s_last_played_us = now_us() - s_start_us;
    s_start_us = 0;
}

int ui_played_minutes(void) { return (int)((s_last_played_us + 30LL * 1000 * 1000) / (60LL * 1000 * 1000)); }

int ui_sound_count(void) { return s_lib->count; }
