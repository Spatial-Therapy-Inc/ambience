// Host tests for the duration dial, the countdown and the swipe order.
#include <assert.h>
#include <stdio.h>
#include <string.h>

#include "session.h"

int main(void) {
    // The durations: the default is 30 minutes, and out-of-range steps stay in the list.
    assert(amb_duration_minutes(AMB_DURATION_DEFAULT) == 30);
    assert(amb_duration_minutes(0) == 5);
    assert(amb_duration_minutes(AMB_DURATION_COUNT - 1) == 120);
    assert(amb_duration_minutes(-3) == 5);
    assert(amb_duration_minutes(99) == 120);
    printf("ok: durations\n");

    // The dial moves with the turn: 30 degrees a step, clockwise up, the other way down, and it stops at the ends.
    float r = 0;
    int s = 4;
    s = amb_dial_turn(s, &r, 100.0f, 115.0f, AMB_DURATION_COUNT);  // 15 degrees: not yet a step
    assert(s == 4 && r == 15.0f);
    s = amb_dial_turn(s, &r, 115.0f, 130.0f, AMB_DURATION_COUNT);  // 30 more: one step up
    assert(s == 5 && r == 0.0f);
    s = amb_dial_turn(s, &r, 130.0f, 100.0f, AMB_DURATION_COUNT);  // back 30: one step down
    assert(s == 4 && r == 0.0f);
    // Crossing 12 o'clock is a small turn, not a jump from the top step to the first.
    r = 0;
    s = amb_dial_turn(4, &r, 350.0f, 10.0f, AMB_DURATION_COUNT);  // +20 degrees: a part step, the same step
    assert(s == 4 && r == 20.0f);
    s = amb_dial_turn(s, &r, 10.0f, 350.0f, AMB_DURATION_COUNT);  // back the other way: -20, the same step
    assert(s == 4 && r == 0.0f);
    // The ends hold: a long turn past the last step is not kept, so turning back answers at once.
    r = 0;
    s = amb_dial_turn(AMB_DURATION_COUNT - 1, &r, 0.0f, 150.0f, AMB_DURATION_COUNT);
    assert(s == AMB_DURATION_COUNT - 1 && r == 0.0f);
    s = amb_dial_turn(s, &r, 150.0f, 120.0f, AMB_DURATION_COUNT);  // 30 back: one step down right away
    assert(s == AMB_DURATION_COUNT - 2);
    s = amb_dial_turn(0, &r, 0.0f, 0.0f, AMB_DURATION_COUNT);
    s = amb_dial_turn(s, &r, 0.0f, -100.0f, AMB_DURATION_COUNT);  // a long turn down from the first step
    assert(s == 0 && r == 0.0f);
    assert(amb_dial_turn(0, &r, 0.0f, 500.0f, 1) == 0);  // one step only: nothing to move to
    printf("ok: dial\n");

    // The countdown: a 30-minute timer, 10 s after its start (in microseconds), and past its end.
    const int64_t total = 30LL * 60 * 1000;
    assert(amb_remaining_ms(0, 10LL * 1000 * 1000, total) == total - 10000);
    assert(amb_remaining_ms(0, total * 1000 + 1000, total) == 0);
    assert(amb_remaining_ms(5000000, 1000000, total) == total + 4000);  // clock went back: no crash, a little extra
    printf("ok: remaining\n");

    char text[16];
    amb_format_remaining(total, text, sizeof(text));
    assert(strcmp(text, "30:00") == 0);
    amb_format_remaining(1, text, sizeof(text));
    assert(strcmp(text, "00:01") == 0);  // a partial second reads as the second it is in
    amb_format_remaining(0, text, sizeof(text));
    assert(strcmp(text, "00:00") == 0);
    amb_format_remaining(120LL * 60 * 1000, text, sizeof(text));
    assert(strcmp(text, "120:00") == 0);
    amb_format_remaining(61500, text, sizeof(text));
    assert(strcmp(text, "01:02") == 0);  // 61.5 s: 62 seconds
    printf("ok: format\n");

    // Swipes: wrap at both ends.
    assert(amb_next_index(0, 3, 1) == 1);
    assert(amb_next_index(2, 3, 1) == 0);
    assert(amb_next_index(0, 3, -1) == 2);
    assert(amb_next_index(1, 0, 1) == 0);
    printf("ok: swipe order\n");

    printf("all session tests passed\n");
    return 0;
}
