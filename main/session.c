#include "session.h"

#include <stdio.h>

static const int DURATION_MINUTES[AMB_DURATION_COUNT] = {5, 10, 15, 20, 30, 45, 60, 90, 120};

int amb_duration_minutes(int index) {
    if (index < 0) index = 0;
    if (index >= AMB_DURATION_COUNT) index = AMB_DURATION_COUNT - 1;
    return DURATION_MINUTES[index];
}

int amb_dial_turn(int step, float *residue_deg, float from_deg, float to_deg, int count) {
    if (count < 1) return 0;
    // The shorter way round: a finger that crosses 12 o'clock has turned a little, not almost a whole circle.
    float turn = to_deg - from_deg;
    if (turn > 180.0f) turn -= 360.0f;
    if (turn < -180.0f) turn += 360.0f;
    *residue_deg += turn;
    while (*residue_deg >= AMB_DIAL_DEG_PER_STEP && step < count - 1) {
        step++;
        *residue_deg -= AMB_DIAL_DEG_PER_STEP;
    }
    while (*residue_deg <= -AMB_DIAL_DEG_PER_STEP && step > 0) {
        step--;
        *residue_deg += AMB_DIAL_DEG_PER_STEP;
    }
    if ((step == count - 1 && *residue_deg > 0) || (step == 0 && *residue_deg < 0)) *residue_deg = 0;
    return step;
}

int64_t amb_remaining_ms(int64_t started_us, int64_t now_us, int64_t total_ms) {
    const int64_t left = total_ms - (now_us - started_us) / 1000;
    return left < 0 ? 0 : left;
}

void amb_format_remaining(int64_t remaining_ms, char *out, size_t size) {
    const long long secs = (remaining_ms + 999) / 1000;  // round up
    snprintf(out, size, "%02lld:%02lld", secs / 60, secs % 60);
}

int amb_next_index(int index, int count, int step) {
    if (count < 1) return 0;
    int next = (index + step) % count;
    if (next < 0) next += count;
    return next;
}
