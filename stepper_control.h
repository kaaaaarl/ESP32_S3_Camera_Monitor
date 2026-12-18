/**********************************************************************
  Filename    : stepper_control.h
  Description : Yaw/pitch control for two 28BYJ-48 steppers on ULN2003 boards.
                Pins, gear ratios, limits and speeds are in config.h.

  Threading   : All functions are safe to call from any task (HTTP/WebSocket
                handlers, loop()). They only post a request; the motors are
                stepped by a dedicated high-priority task/timer so Wi-Fi and
                camera load cannot stall them.

  Units       : Angles are axis degrees (after the planetary gear),
                0 = position at power-on (or after stepper_set_zero()).
**********************************************************************/
#ifndef STEPPER_CONTROL_H
#define STEPPER_CONTROL_H

#include <stdbool.h>
#include <stdint.h>

typedef enum {
    AXIS_YAW   = 0,
    AXIS_PITCH = 1,
    AXIS_COUNT = 2,
    AXIS_ALL   = -1,   // only valid where noted
} stepper_axis_t;

typedef struct {
    float    deg;          // current position (axis degrees)
    float    target_deg;   // current target (axis degrees)
    float    min_deg;      // soft limit
    float    max_deg;      // soft limit
    float    speed_dps;    // current speed (axis degrees per second, signed)
    bool     moving;       // motor still has steps to go
    bool     powered;      // coils energised
    bool     jogging;      // in velocity (joystick) mode
    int32_t  steps;        // raw motor half-step position
} stepper_state_t;

/** Configure pins and start the stepper task. Coils start released. */
bool stepper_init(void);

/**
 * Velocity (joystick) control. yaw/pitch in -1.0 .. 1.0 (fraction of max speed),
 * 0 decelerates to a stop. Movement stops at the soft limits.
 * Must be repeated at least every JOY_TIMEOUT_MS while non-zero, otherwise the
 * axes decelerate to a stop (safety when a client disconnects).
 */
void stepper_jog(float yaw, float pitch);

/** Move to absolute axis angles (clamped to soft limits). Leaves jog mode. */
bool stepper_goto_deg(float yaw_deg, float pitch_deg);

/** Move one axis to an absolute angle (clamped). Leaves jog mode for that axis. */
bool stepper_goto_axis_deg(stepper_axis_t axis, float deg);

/** Decelerate to a stop. axis may be AXIS_ALL. */
void stepper_stop(stepper_axis_t axis);

/** Stop immediately without deceleration (may lose steps). axis may be AXIS_ALL. */
void stepper_halt(stepper_axis_t axis);

/** Declare the current position as 0 deg. axis may be AXIS_ALL. */
void stepper_set_zero(stepper_axis_t axis);

/** De-energise the coils (only when not moving). axis may be AXIS_ALL. */
void stepper_release(stepper_axis_t axis);

/** Keep coils energised while idle (true) or release after moves (false). */
void stepper_set_hold(stepper_axis_t axis, bool hold);

/** Snapshot of one axis. */
void stepper_get_state(stepper_axis_t axis, stepper_state_t *out);

/**
 * Motors on/off. Off: both axes halt at once, coils are released and
 * jog/goto requests are ignored (goto returns false). The setting is saved
 * in NVS and restored by stepper_init() (default MOTORS_ENABLED_DEFAULT).
 */
void stepper_set_enabled(bool enabled);
bool stepper_is_enabled(void);

/** True if any axis is moving. */
bool stepper_is_moving(void);

/**
 * Called once when a jogging axis reaches a soft limit (at_max = true for the
 * upper limit). Runs in the stepper task context: keep it short and non-blocking
 * (e.g. post a message / queue work). Pass NULL to remove.
 */
typedef void (*stepper_limit_cb_t)(stepper_axis_t axis, bool at_max);
void stepper_set_limit_callback(stepper_limit_cb_t cb);

#endif // STEPPER_CONTROL_H
