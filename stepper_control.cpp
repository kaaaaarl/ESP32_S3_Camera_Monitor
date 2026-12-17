/**********************************************************************
  Filename    : stepper_control.cpp
  Description : STUB implementation of stepper_control.h so the firmware
                builds. Only tracks target angles; does not drive motors.
                Replaced by the real AccelStepper implementation.
**********************************************************************/
#include "stepper_control.h"
#include "config.h"
#include <Arduino.h>

static stepper_state_t s_state[AXIS_COUNT];

static float clampf(float v, float lo, float hi) { return v < lo ? lo : (v > hi ? hi : v); }

bool stepper_init(void) {
    s_state[AXIS_YAW]   = {0, 0, YAW_MIN_DEG, YAW_MAX_DEG, 0, false, false, false, 0};
    s_state[AXIS_PITCH] = {0, 0, PITCH_MIN_DEG, PITCH_MAX_DEG, 0, false, false, false, 0};
    Serial.println("[Stepper] STUB initialised (motors not driven)");
    return true;
}

void stepper_jog(float yaw, float pitch) { (void)yaw; (void)pitch; }

bool stepper_goto_axis_deg(stepper_axis_t axis, float deg) {
    if (axis < 0 || axis >= AXIS_COUNT) return false;
    stepper_state_t &s = s_state[axis];
    s.target_deg = s.deg = clampf(deg, s.min_deg, s.max_deg);
    return true;
}

bool stepper_goto_deg(float yaw_deg, float pitch_deg) {
    return stepper_goto_axis_deg(AXIS_YAW, yaw_deg) && stepper_goto_axis_deg(AXIS_PITCH, pitch_deg);
}

void stepper_stop(stepper_axis_t axis) { (void)axis; }
void stepper_halt(stepper_axis_t axis) { (void)axis; }

void stepper_set_zero(stepper_axis_t axis) {
    for (int i = 0; i < AXIS_COUNT; i++)
        if (axis == AXIS_ALL || axis == i) s_state[i].deg = s_state[i].target_deg = 0;
}

void stepper_release(stepper_axis_t axis) { (void)axis; }
void stepper_set_hold(stepper_axis_t axis, bool hold) { (void)axis; (void)hold; }

void stepper_get_state(stepper_axis_t axis, stepper_state_t *out) {
    if (!out || axis < 0 || axis >= AXIS_COUNT) return;
    *out = s_state[axis];
}

bool stepper_is_moving(void) { return false; }

void stepper_set_limit_callback(stepper_limit_cb_t cb) { (void)cb; }
