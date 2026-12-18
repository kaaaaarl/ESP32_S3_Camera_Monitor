/**********************************************************************
  Filename    : stepper_control.cpp
  Description : Yaw/pitch control for two 28BYJ-48 steppers on ULN2003 boards
                (AccelStepper HALF4WIRE, pins passed as IN1, IN3, IN2, IN4).
                API contract: stepper_control.h. Configuration: config.h.

  Timing design
  -------------
  AccelStepper::run() is NOT called from an interrupt:
    - it uses float math; on the ESP32-S3 (Xtensa) the FPU context is saved
      lazily per task, so FPU use inside an ISR corrupts task FPU state or
      raises a coprocessor exception,
    - its code (and digitalWrite) lives in flash, not IRAM.
  Instead a dedicated task ("stepper", pinned to core 1, highest priority)
  owns both AccelStepper objects and calls run() (priority
  configMAX_PRIORITIES - 2, just below the IPC task). It sleeps on a task
  notification that is given by:
    - a hardware timer (timer group 1, timer 1, 1 MHz) in ONE-SHOT mode. After
      every pass the task computes when the next step of either motor is due
      and arms the alarm for exactly that moment (30 us .. 5 ms ahead),
    - every API call (commands are processed immediately),
    - a FreeRTOS tick timeout as fallback (1 tick while moving, 10 ms idle).
  Why one-shot instead of a fixed 4-5 kHz tick: AccelStepper stores the time
  of the actual step (_lastStepTime = micros()), so with a fixed polling grid
  every step interval is rounded UP to the grid (200 us grid: 900 steps/s ->
  833 steps/s, and joystick speeds collapse to a few discrete values). Waking
  exactly when a step is due keeps the speed error at the ISR->task latency
  (a few us, ~1%), and the task only wakes ~once per step (<= 2x900/s) plus
  housekeeping, so it costs far less CPU than a 5 kHz tick. Neither Wi-Fi
  (core 0) nor the camera task (core 0) nor HTTP handlers (lower priority) can
  delay it; the task always blocks between steps, so the Arduino loop, HTTP
  handlers and the idle task on core 1 still run (no watchdog issues).

  Thread safety
  -------------
  Only the stepper task touches the AccelStepper objects and axis state. API
  functions post commands into a FreeRTOS queue (order preserved, e.g. JOY
  followed by GOTO) and notify the task. The task publishes a per-axis
  stepper_state_t snapshot after every pass under a spinlock;
  stepper_get_state() copies it under the same spinlock (consistent snapshot).

  Units
  -----
  Axis degrees * steps_per_deg = motor half-steps, steps_per_deg =
  MOTOR_HALFSTEPS_PER_REV * GEAR_RATIO / 360 (yaw ~34.1, pitch ~68.3), negated
  when YAW_/PITCH_INVERT is set. stepper_set_zero() does not reset the
  AccelStepper position (that would break the coil phase); it stores an
  offset instead. stepper_state_t.steps is the half-step position relative to
  that zero.
**********************************************************************/
#include "stepper_control.h"
#include "config.h"

#include <Arduino.h>
#include <AccelStepper.h>
#include <Preferences.h>
#include <math.h>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/queue.h"
#include "driver/timer.h"

namespace {

// ---------------------------------------------------------------- tuning
constexpr timer_group_t kTimerGroup  = TIMER_GROUP_1;
constexpr timer_idx_t   kTimerIdx    = TIMER_1;
constexpr uint32_t      kMinAlarmUs  = 30;     // never arm closer than this
constexpr uint32_t      kMaxAlarmUs  = 5000;   // housekeeping while moving slowly
constexpr uint32_t      kIdlePollMs  = 10;     // housekeeping while idle
constexpr float         kMaxRampDt   = 0.005f; // s, cap for speed ramp step
constexpr float         kJogDeadband = 0.001f; // |jog| below this counts as 0
constexpr float         kMinSpeed    = 1.0f;   // half-steps/s, AccelStepper needs > 0
// Above everything else on core 1 (loop 1, HTTP 5, lwIP 18), below the IPC task (max)
// that flash operations need. Wi-Fi and the camera task live on core 0.
constexpr UBaseType_t   kTaskPrio    = configMAX_PRIORITIES - 2;
constexpr uint32_t      kTaskStack   = 4096;
constexpr BaseType_t    kTaskCore    = 1;
constexpr UBaseType_t   kQueueLen    = 16;
constexpr TickType_t    kSendTimeout = pdMS_TO_TICKS(5);
constexpr const char   *kPrefsNs     = "pantilt";
constexpr const char   *kPrefsMotors = "motors";

// AccelStepper that remembers when it last stepped, so the task knows when
// the next step is due (AccelStepper keeps _lastStepTime private).
class AxisStepper : public AccelStepper {
public:
    AxisStepper(uint8_t in1, uint8_t in2, uint8_t in3, uint8_t in4)
        // HALF4WIRE expects IN1, IN3, IN2, IN4. enable=false: pins untouched until init.
        : AccelStepper(AccelStepper::HALF4WIRE, in1, in3, in2, in4, false) {}

    // Microseconds until the next step is due (0 = now), UINT32_MAX if no step pending.
    uint32_t usUntilNextStep(uint32_t nowUs) const {
        if (_stepInterval == 0) return UINT32_MAX;
        uint32_t elapsed = nowUs - _lastStepUs;
        return elapsed >= _stepInterval ? 0 : (uint32_t)(_stepInterval - elapsed);
    }

    // Energise the coils with the pattern of the current position.
    // (enableOutputs() alone only sets pinMode; the pins stay LOW until the next step.)
    void energize() {
        enableOutputs();
        AccelStepper::step(currentPosition());
    }

protected:
    void step(long s) override {
        _lastStepUs = micros();   // >= AccelStepper's own timestamp, so never early
        AccelStepper::step(s);
    }

private:
    uint32_t _lastStepUs = 0;
};

AxisStepper s_yawMotor(YAW_PIN_IN1, YAW_PIN_IN2, YAW_PIN_IN3, YAW_PIN_IN4);
AxisStepper s_pitchMotor(PITCH_PIN_IN1, PITCH_PIN_IN2, PITCH_PIN_IN3, PITCH_PIN_IN4);

// Task-owned axis state (only touched by the stepper task after init).
struct Axis {
    AxisStepper *m;
    float    stepsPerDeg;   // signed (negative when inverted)
    float    minDeg, maxDeg;
    long     offset;        // AccelStepper position of axis 0 deg
    long     lo, hi;        // soft limits in half-steps relative to offset
    int8_t   jogDir;        // motor direction while jogging (+1/-1), 0 = not jogging
    bool     limitReported;
    uint32_t lastJogMs;
    float    reqSpeed;      // requested max speed (half-steps/s)
    bool     hold;
    bool     powered;
    bool     idleValid;
    uint32_t idleSinceMs;
};

Axis s_axis[AXIS_COUNT];

enum CmdType : uint8_t { CMD_JOG, CMD_GOTO, CMD_STOP, CMD_HALT, CMD_ZERO, CMD_RELEASE, CMD_HOLD, CMD_ENABLE };

struct Cmd {
    CmdType type;
    int8_t  axis;           // single-axis commands, may be AXIS_ALL
    bool    flag;           // CMD_HOLD
    bool    use[AXIS_COUNT];// CMD_JOG / CMD_GOTO: which axes
    float   v[AXIS_COUNT];  // jog fraction or goto degrees
};

QueueHandle_t      s_queue = nullptr;
TaskHandle_t       s_task  = nullptr;
volatile stepper_limit_cb_t s_limitCb = nullptr;
volatile bool      s_enabled     = true;   // API view (set by stepper_set_enabled)
bool               s_taskEnabled = true;   // stepper task view (CMD_ENABLE)

portMUX_TYPE       s_snapMux = portMUX_INITIALIZER_UNLOCKED;
stepper_state_t    s_snap[AXIS_COUNT];

// ---------------------------------------------------------------- helpers
inline bool axisSelected(int8_t sel, int i) { return sel == AXIS_ALL || sel == i; }
inline bool validAxis(stepper_axis_t a) { return a >= 0 && a < AXIS_COUNT; }
inline bool validAxisOrAll(stepper_axis_t a) { return a == AXIS_ALL || validAxis(a); }

long degToRel(const Axis &a, float deg) {
    if (deg < a.minDeg) deg = a.minDeg;
    if (deg > a.maxDeg) deg = a.maxDeg;
    long s = lroundf(deg * a.stepsPerDeg);
    if (s < a.lo) s = a.lo;
    if (s > a.hi) s = a.hi;
    return s;
}

void ensurePowered(Axis &a) {
    if (!a.powered) {
        a.m->energize();
        a.powered = true;
    }
    a.idleValid = false;
}

void endJog(Axis &a) {
    a.jogDir = 0;
    a.limitReported = false;
}

// Decelerate to a stop (AccelStepper::stop()), target kept inside the limits.
void decelStop(Axis &a) {
    AxisStepper &m = *a.m;
    endJog(a);
    a.reqSpeed = m.maxSpeed();          // no extra speed ramp, stop() handles decel
    if (m.speed() == 0.0f) {
        m.moveTo(m.currentPosition());
        return;
    }
    m.stop();
    long t = m.targetPosition();
    if (t > a.offset + a.hi) m.moveTo(a.offset + a.hi);
    if (t < a.offset + a.lo) m.moveTo(a.offset + a.lo);
}

void applyJog(Axis &a, float v, uint32_t nowMs) {
    if (isnan(v)) v = 0.0f;
    if (v > 1.0f) v = 1.0f;
    if (v < -1.0f) v = -1.0f;

    if (fabsf(v) < kJogDeadband) {
        // 0 only affects an axis that is jogging (a running GOTO keeps going).
        if (a.jogDir != 0) decelStop(a);
        return;
    }

    AxisStepper &m = *a.m;
    int8_t dir = ((v > 0.0f) == (a.stepsPerDeg > 0.0f)) ? 1 : -1;   // motor direction
    if (dir != a.jogDir) a.limitReported = false;
    a.jogDir    = dir;
    a.lastJogMs = nowMs;
    a.reqSpeed  = fabsf(v) * STEPPER_MAX_SPEED;
    if (a.reqSpeed < kMinSpeed) a.reqSpeed = kMinSpeed;

    long target = a.offset + (dir > 0 ? a.hi : a.lo);
    if (target != m.currentPosition() || m.isRunning()) ensurePowered(a);
    m.moveTo(target);   // reversing: AccelStepper decelerates, then accelerates back
}

void applyGoto(Axis &a, float deg) {
    if (isnan(deg)) return;
    AxisStepper &m = *a.m;
    endJog(a);
    a.reqSpeed = STEPPER_MAX_SPEED;
    long target = a.offset + degToRel(a, deg);
    if (target != m.currentPosition() || m.isRunning()) ensurePowered(a);
    m.moveTo(target);
}

void applyHalt(Axis &a) {
    endJog(a);
    a.m->setCurrentPosition(a.m->currentPosition());   // speed 0, target = here
}

void applyCommand(const Cmd &c, uint32_t nowMs) {
    if (c.type == CMD_ENABLE) s_taskEnabled = c.flag;
    // Motors off: drop anything that would move or energise them.
    if (!s_taskEnabled && (c.type == CMD_JOG || c.type == CMD_GOTO)) return;
    for (int i = 0; i < AXIS_COUNT; i++) {
        Axis &a = s_axis[i];
        switch (c.type) {
        case CMD_JOG:
            if (c.use[i]) applyJog(a, c.v[i], nowMs);
            break;
        case CMD_GOTO:
            if (c.use[i]) applyGoto(a, c.v[i]);
            break;
        case CMD_STOP:
            if (axisSelected(c.axis, i)) decelStop(a);
            break;
        case CMD_HALT:
            if (axisSelected(c.axis, i)) applyHalt(a);
            break;
        case CMD_ZERO:
            // Moving: stop immediately, the stop position becomes 0. The AccelStepper
            // position is kept (coil phase), only the offset changes.
            if (axisSelected(c.axis, i)) {
                applyHalt(a);
                a.offset = a.m->currentPosition();
            }
            break;
        case CMD_RELEASE:
            if (axisSelected(c.axis, i) && !a.m->isRunning()) {
                a.m->disableOutputs();
                a.powered = false;
            }
            break;
        case CMD_HOLD:
            if (axisSelected(c.axis, i)) {
                a.hold = c.flag;
                if (a.hold && s_taskEnabled && !a.powered && !a.m->isRunning()) {
                    a.m->energize();       // hold now, not only after the next move
                    a.powered = true;
                }
                if (!a.hold) {             // release delay counts from now
                    a.idleValid = false;
                }
            }
            break;
        case CMD_ENABLE:
            if (!c.flag) {             // off: stop at once, coils off
                applyHalt(a);
                a.m->disableOutputs();
                a.powered = false;
            } else if (a.hold && !a.powered) {
                a.m->energize();
                a.powered = true;
            }
            break;
        }
    }
}

// Ramp the max speed down at STEPPER_ACCEL when a lower jog speed is requested
// (AccelStepper::setMaxSpeed() alone would drop the speed abruptly).
void applySpeedLimit(Axis &a, float dt) {
    AxisStepper &m = *a.m;
    const float want = a.reqSpeed;
    const float cur  = fabsf(m.speed());
    if (m.isRunning() && cur > want + 0.5f) {
        float next = cur - STEPPER_ACCEL * dt;
        if (next < want) next = want;
        if (next < kMinSpeed) next = kMinSpeed;
        m.setMaxSpeed(next);
    } else if (m.maxSpeed() != want) {
        m.setMaxSpeed(want);
    }
}

void afterRun(Axis &a, int idx, uint32_t nowMs) {
    AxisStepper &m = *a.m;
    if (m.isRunning()) {
        a.idleValid = false;
        return;
    }
    if (!a.idleValid) {
        a.idleValid   = true;
        a.idleSinceMs = nowMs;
    }
    if (a.jogDir != 0 && !a.limitReported) {
        long limit = a.offset + (a.jogDir > 0 ? a.hi : a.lo);
        if (m.currentPosition() == limit) {
            a.limitReported = true;
            bool atMax = (a.jogDir > 0) == (a.stepsPerDeg > 0.0f);
            stepper_limit_cb_t cb = s_limitCb;
            if (cb) cb((stepper_axis_t)idx, atMax);
        }
    }
    if (a.powered && !a.hold && (uint32_t)(nowMs - a.idleSinceMs) >= STEPPER_RELEASE_DELAY_MS) {
        m.disableOutputs();
        a.powered = false;
    }
}

void fillState(const Axis &a, stepper_state_t &s) {
    AxisStepper &m = *a.m;
    long pos     = m.currentPosition() - a.offset;
    s.deg        = (float)pos / a.stepsPerDeg;
    s.target_deg = (float)(m.targetPosition() - a.offset) / a.stepsPerDeg;
    s.min_deg    = a.minDeg;
    s.max_deg    = a.maxDeg;
    s.speed_dps  = m.speed() / a.stepsPerDeg;
    s.moving     = m.isRunning();
    s.powered    = a.powered;
    s.jogging    = a.jogDir != 0;
    s.steps      = (int32_t)pos;
}

void publishState() {
    stepper_state_t tmp[AXIS_COUNT];
    for (int i = 0; i < AXIS_COUNT; i++) fillState(s_axis[i], tmp[i]);
    portENTER_CRITICAL(&s_snapMux);
    for (int i = 0; i < AXIS_COUNT; i++) s_snap[i] = tmp[i];
    portEXIT_CRITICAL(&s_snapMux);
}

// ---------------------------------------------------------------- timer
bool s_timerOk = false;

bool IRAM_ATTR onTimerAlarm(void *) {
    BaseType_t woken = pdFALSE;
    vTaskNotifyGiveFromISR(s_task, &woken);
    return woken == pdTRUE;   // driver yields at the end of the ISR
}

// Called from the stepper task so the interrupt is allocated on core 1.
bool setupTimer() {
    timer_config_t cfg = {};
    cfg.alarm_en    = TIMER_ALARM_DIS;
    cfg.counter_en  = TIMER_PAUSE;
    cfg.intr_type   = TIMER_INTR_LEVEL;
    cfg.counter_dir = TIMER_COUNT_UP;
    cfg.auto_reload = TIMER_AUTORELOAD_DIS;   // one-shot, re-armed by the task
    cfg.divider     = APB_CLK_FREQ / 1000000; // 1 MHz
#if SOC_TIMER_GROUP_SUPPORT_XTAL
    cfg.clk_src     = TIMER_SRC_CLK_APB;
#endif
    if (timer_init(kTimerGroup, kTimerIdx, &cfg) != ESP_OK) return false;
    timer_set_counter_value(kTimerGroup, kTimerIdx, 0);
    if (timer_isr_callback_add(kTimerGroup, kTimerIdx, onTimerAlarm, nullptr, 0) != ESP_OK) return false;
    return timer_start(kTimerGroup, kTimerIdx) == ESP_OK;
}

void armAlarm(uint32_t us) {
    // Counter restarts at 0, so the alarm value is always in the future
    // (us >= kMinAlarmUs is far more than these three calls take).
    timer_set_counter_value(kTimerGroup, kTimerIdx, 0);
    timer_set_alarm_value(kTimerGroup, kTimerIdx, us);
    timer_set_alarm(kTimerGroup, kTimerIdx, TIMER_ALARM_EN);
}

// ---------------------------------------------------------------- task
void stepperTask(void *) {
    s_timerOk = setupTimer();
    if (!s_timerOk) {
        Serial.println("[Stepper] WARNING: hardware timer init failed, falling back to 1 kHz tick (slower, jittery)");
    }

    uint32_t lastUs  = micros();
    bool     pending = false;   // a step is scheduled

    for (;;) {
        ulTaskNotifyTake(pdTRUE, pending ? 1 : pdMS_TO_TICKS(kIdlePollMs));

        const uint32_t nowMs = millis();
        Cmd c;
        while (xQueueReceive(s_queue, &c, 0) == pdTRUE) applyCommand(c, nowMs);

        const uint32_t nowUs = micros();
        float dt = (float)(nowUs - lastUs) * 1e-6f;
        if (dt > kMaxRampDt) dt = kMaxRampDt;
        lastUs = nowUs;

        for (int i = 0; i < AXIS_COUNT; i++) {
            Axis &a = s_axis[i];
            if (a.jogDir != 0 && (uint32_t)(nowMs - a.lastJogMs) > JOY_TIMEOUT_MS) {
                decelStop(a);   // client stopped sending JOY
            }
            applySpeedLimit(a, dt);
            a.m->run();
        }
        for (int i = 0; i < AXIS_COUNT; i++) afterRun(s_axis[i], i, nowMs);
        publishState();

        // Schedule the next wake-up for the earliest pending step.
        const uint32_t t = micros();
        uint32_t wait = UINT32_MAX;
        for (int i = 0; i < AXIS_COUNT; i++) {
            uint32_t w = s_axis[i].m->usUntilNextStep(t);
            if (w < wait) wait = w;
        }
        pending = wait != UINT32_MAX;
        if (pending && s_timerOk) {
            if (wait < kMinAlarmUs) wait = kMinAlarmUs;
            if (wait > kMaxAlarmUs) wait = kMaxAlarmUs;
            armAlarm(wait);
        }
    }
}

bool post(const Cmd &c) {
    if (!s_queue || !s_task) return false;
    if (xQueueSend(s_queue, &c, kSendTimeout) != pdTRUE) return false;
    xTaskNotifyGive(s_task);
    return true;
}

Cmd makeCmd(CmdType t, int8_t axis = AXIS_ALL, bool flag = false) {
    Cmd c = {};
    c.type = t;
    c.axis = axis;
    c.flag = flag;
    return c;
}

void initAxis(Axis &a, AxisStepper *m, float gear, bool invert, float minDeg, float maxDeg, bool hold) {
    a.m           = m;
    a.stepsPerDeg = MOTOR_HALFSTEPS_PER_REV * gear / 360.0f * (invert ? -1.0f : 1.0f);
    a.minDeg      = minDeg;
    a.maxDeg      = maxDeg;
    a.offset      = 0;
    const double s1 = (double)minDeg * (double)a.stepsPerDeg;
    const double s2 = (double)maxDeg * (double)a.stepsPerDeg;
    a.lo          = (long)ceil((s1 < s2 ? s1 : s2) - 1e-3);
    a.hi          = (long)floor((s1 < s2 ? s2 : s1) + 1e-3);
    a.jogDir      = 0;
    a.limitReported = false;
    a.lastJogMs   = 0;
    a.reqSpeed    = STEPPER_MAX_SPEED;
    a.hold        = hold;
    a.powered     = false;
    a.idleValid   = false;
    a.idleSinceMs = 0;

    m->setMaxSpeed(STEPPER_MAX_SPEED);
    m->setAcceleration(STEPPER_ACCEL);
    m->enableOutputs();    // pins -> OUTPUT
    m->disableOutputs();   // all LOW: coils released at boot
}

} // namespace

// ==================================================================== API

bool stepper_init(void) {
    if (s_task) return true;

    {
        Preferences prefs;
        bool en = MOTORS_ENABLED_DEFAULT != 0;
        if (prefs.begin(kPrefsNs, false)) {   // read-write: creates the namespace on first boot (no NOT_FOUND error)
            en = prefs.getBool(kPrefsMotors, en);
            prefs.end();
        }
        s_enabled = s_taskEnabled = en;
    }

    initAxis(s_axis[AXIS_YAW], &s_yawMotor, YAW_GEAR_RATIO, YAW_INVERT != 0,
             YAW_MIN_DEG, YAW_MAX_DEG, YAW_HOLD_WHEN_IDLE != 0);
    initAxis(s_axis[AXIS_PITCH], &s_pitchMotor, PITCH_GEAR_RATIO, PITCH_INVERT != 0,
             PITCH_MIN_DEG, PITCH_MAX_DEG, PITCH_HOLD_WHEN_IDLE != 0);
    publishState();

    s_queue = xQueueCreate(kQueueLen, sizeof(Cmd));
    if (!s_queue) {
        Serial.println("[Stepper] ERROR: queue alloc failed");
        return false;
    }
    if (xTaskCreatePinnedToCore(stepperTask, "stepper", kTaskStack, nullptr, kTaskPrio,
                                &s_task, kTaskCore) != pdPASS) {
        s_task = nullptr;
        vQueueDelete(s_queue);
        s_queue = nullptr;
        Serial.println("[Stepper] ERROR: task create failed");
        return false;
    }

    Serial.printf("[Stepper] yaw IN1-4=%d,%d,%d,%d %.2f steps/deg%s | pitch IN1-4=%d,%d,%d,%d %.2f steps/deg%s | "
                  "max %.0f hs/s, accel %.0f hs/s^2, coils released, motors %s\n",
                  YAW_PIN_IN1, YAW_PIN_IN2, YAW_PIN_IN3, YAW_PIN_IN4,
                  (double)fabsf(s_axis[AXIS_YAW].stepsPerDeg), YAW_INVERT ? " (inv)" : "",
                  PITCH_PIN_IN1, PITCH_PIN_IN2, PITCH_PIN_IN3, PITCH_PIN_IN4,
                  (double)fabsf(s_axis[AXIS_PITCH].stepsPerDeg), PITCH_INVERT ? " (inv)" : "",
                  (double)STEPPER_MAX_SPEED, (double)STEPPER_ACCEL, s_enabled ? "ON" : "OFF");
    return true;
}

void stepper_jog(float yaw, float pitch) {
    if (!s_enabled) return;
    Cmd c = makeCmd(CMD_JOG);
    c.use[AXIS_YAW]   = c.use[AXIS_PITCH] = true;
    c.v[AXIS_YAW]     = yaw;
    c.v[AXIS_PITCH]   = pitch;
    post(c);
}

bool stepper_goto_deg(float yaw_deg, float pitch_deg) {
    if (!s_enabled) return false;
    if (isnan(yaw_deg) || isnan(pitch_deg)) return false;
    Cmd c = makeCmd(CMD_GOTO);
    c.use[AXIS_YAW]   = c.use[AXIS_PITCH] = true;
    c.v[AXIS_YAW]     = yaw_deg;
    c.v[AXIS_PITCH]   = pitch_deg;
    return post(c);
}

bool stepper_goto_axis_deg(stepper_axis_t axis, float deg) {
    if (!s_enabled) return false;
    if (!validAxis(axis) || isnan(deg)) return false;
    Cmd c = makeCmd(CMD_GOTO);
    c.use[axis] = true;
    c.v[axis]   = deg;
    return post(c);
}

void stepper_stop(stepper_axis_t axis) {
    if (validAxisOrAll(axis)) post(makeCmd(CMD_STOP, axis));
}

void stepper_halt(stepper_axis_t axis) {
    if (validAxisOrAll(axis)) post(makeCmd(CMD_HALT, axis));
}

void stepper_set_zero(stepper_axis_t axis) {
    if (validAxisOrAll(axis)) post(makeCmd(CMD_ZERO, axis));
}

void stepper_release(stepper_axis_t axis) {
    if (validAxisOrAll(axis)) post(makeCmd(CMD_RELEASE, axis));
}

void stepper_set_hold(stepper_axis_t axis, bool hold) {
    if (validAxisOrAll(axis)) post(makeCmd(CMD_HOLD, axis, hold));
}

void stepper_get_state(stepper_axis_t axis, stepper_state_t *out) {
    if (!out || !validAxis(axis)) return;
    portENTER_CRITICAL(&s_snapMux);
    *out = s_snap[axis];
    portEXIT_CRITICAL(&s_snapMux);
}

bool stepper_is_moving(void) {
    bool moving = false;
    portENTER_CRITICAL(&s_snapMux);
    for (int i = 0; i < AXIS_COUNT; i++) moving = moving || s_snap[i].moving;
    portEXIT_CRITICAL(&s_snapMux);
    return moving;
}

void stepper_set_enabled(bool enabled) {
    if (enabled == s_enabled) return;
    s_enabled = enabled;
    post(makeCmd(CMD_ENABLE, AXIS_ALL, enabled));
    Preferences prefs;
    if (prefs.begin(kPrefsNs, false)) {
        prefs.putBool(kPrefsMotors, enabled);
        prefs.end();
    }
    Serial.printf("[Stepper] motors %s\n", enabled ? "ON" : "OFF");
}

bool stepper_is_enabled(void) {
    return s_enabled;
}

void stepper_set_limit_callback(stepper_limit_cb_t cb) {
    s_limitCb = cb;
}
