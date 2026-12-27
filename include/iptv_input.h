/* ProsperoTV - native PS5 IPTV client derived from ps5-native-app-boilerplate.
 * Copyright (C) 2026 BlackBearReloaded
 * SPDX-License-Identifier: GPL-3.0-or-later */

#ifndef IPTV_INPUT_H
#define IPTV_INPUT_H

#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Edge-triggered actions emitted by the native DualSense poller. */
typedef enum {
    IPTV_INPUT_CROSS,
    IPTV_INPUT_CIRCLE,
    IPTV_INPUT_SQUARE,
    IPTV_INPUT_TRIANGLE,
    IPTV_INPUT_OPTIONS,
    IPTV_INPUT_L1,
    IPTV_INPUT_R1,
    IPTV_INPUT_TOUCHPAD,
    IPTV_INPUT_UP,
    IPTV_INPUT_DOWN,
    IPTV_INPUT_LEFT,
    IPTV_INPUT_RIGHT,
    /* Always pauses or resumes, even through an open menu. */
    IPTV_INPUT_PLAY_PAUSE,
    IPTV_INPUT_GO_LIVE, /* logical R2 from remotes and scripts */
    IPTV_INPUT_L2,      /* the channel list on live TV */
    IPTV_INPUT_PAD_R2,  /* normal digital press */
    IPTV_INPUT_PAD_R2_DEEP, /* analog press for VOD speed */
    IPTV_INPUT_COUNT
} iptv_input_action_t;

typedef struct {
    iptv_input_action_t action;
    bool pressed;
} iptv_input_event_t;

/* Safe defaults: 64/255 stick dead zone, 350 ms initial delay, 110 ms repeat. */
#define IPTV_INPUT_STICK_DEADZONE 64U
#define IPTV_INPUT_REPEAT_DELAY_MS 350U
#define IPTV_INPUT_REPEAT_MS 110U

/* R2 travel is 0..255. Start disarmed: reopening a film after a speed change
 * must not count a trigger that is still held as a second press. */
#define IPTV_INPUT_R2_SPEED_PRESS 230U /* ceil(90% of 255) */
#define IPTV_INPUT_R2_SPEED_RELEASE 64U

static inline bool iptv_input_r2_speed_press(bool *armed, unsigned travel)
{
    if (travel <= IPTV_INPUT_R2_SPEED_RELEASE)
        *armed = true;
    if (!*armed || travel < IPTV_INPUT_R2_SPEED_PRESS)
        return false;
    *armed = false;
    return true;
}

bool iptv_input_init(void);
void iptv_input_poll(void);
bool iptv_input_next(iptv_input_event_t* event);
bool iptv_input_pressed(iptv_input_action_t action);
void iptv_input_shutdown(void);
/* Scripted hardware tests: an action to deliver delay_ms after iptv_input_schedule_start().
 * At most 64 are kept; false when there is no room. Nothing is scheduled outside tests. */
bool iptv_input_schedule(unsigned delay_ms, iptv_input_action_t action);
/* Starts the clock of the scheduled actions, once: later calls change nothing until all fired. */
void iptv_input_schedule_start(void);

#ifdef __cplusplus
}
#endif

#endif
