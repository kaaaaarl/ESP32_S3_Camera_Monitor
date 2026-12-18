/**********************************************************************
  Filename    : control_protocol.cpp
  Description : Command dispatcher and photo store for the control protocol.
                See control_protocol.h and docs/PROTOCOL.md.
**********************************************************************/
#include "control_protocol.h"

#include <ctype.h>
#include <errno.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/time.h>
#include <time.h>

#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "esp_camera.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_wifi.h"

#include "config.h"
#include "led_control.h"
#if SAVE_PHOTOS_TO_SD
#include "sd_read_write.h"
#endif

static const char *TAG = "control";

typedef struct {
    int32_t  id;     // 0 = empty
    uint8_t *buf;    // JPEG copy in PSRAM
    size_t   len;
    char     ts[CONTROL_TS_LEN];
} photo_slot_t;

static photo_slot_t         s_slots[CONTROL_PHOTO_SLOTS];
static int32_t              s_next_id = 1;
static SemaphoreHandle_t    s_photo_lock = NULL;
static control_event_sink_t s_sink = NULL;

#define PHOTO_LOCK_TIMEOUT pdMS_TO_TICKS(3000)

// ------------------------------------------------------------------
// Helpers
// ------------------------------------------------------------------

// Round to one decimal and avoid "-0.0"
static float round1(float v)
{
    float r = roundf(v * 10.0f) / 10.0f;
    return (r == 0.0f) ? 0.0f : r;
}

static float clampf(float v, float lo, float hi)
{
    return v < lo ? lo : (v > hi ? hi : v);
}

static bool parse_float(const char *s, float *out)
{
    if (!s || !*s) {
        return false;
    }
    char *end = NULL;
    float v = strtof(s, &end);
    if (end == s || *end != '\0' || !isfinite(v)) {
        return false;
    }
    *out = v;
    return true;
}

uint32_t control_unix_time(void)
{
    time_t now = time(NULL);
    return (now >= (time_t)CONTROL_TIME_VALID_FROM) ? (uint32_t)now : 0;
}

void control_timestamp(char out[CONTROL_TS_LEN])
{
    time_t now = (time_t)control_unix_time();
    struct tm tm_now;
    if (now == 0 || !localtime_r(&now, &tm_now) ||
        strftime(out, CONTROL_TS_LEN, "%Y%m%d_%H%M%S", &tm_now) != CONTROL_TS_LEN - 1) {
        strcpy(out, "00000000_000000");
    }
}

size_t control_format_state(char *buf, size_t len)
{
    stepper_state_t y, p;
    stepper_get_state(AXIS_YAW, &y);
    stepper_get_state(AXIS_PITCH, &p);
    int moving  = (y.moving ? 1 : 0) | (p.moving ? 2 : 0);
    int powered = (y.powered ? 1 : 0) | (p.powered ? 2 : 0);
    int n = snprintf(buf, len, "STATE %.1f %.1f %d %d %lu",
                     round1(y.deg), round1(p.deg), moving, powered,
                     (unsigned long)control_unix_time());
    return (n < 0) ? 0 : ((size_t)n >= len ? len - 1 : (size_t)n);
}

extern bool g_apMode;      // ESP32_S3_Camera_Monitor.ino
extern bool g_cameraOk;    // ESP32_S3_Camera_Monitor.ino

int control_wifi_rssi(void)
{
    wifi_ap_record_t ap;
    if (g_apMode || esp_wifi_sta_get_ap_info(&ap) != ESP_OK) {
        return 0;
    }
    return ap.rssi;
}

bool control_camera_ok(void)
{
    return g_cameraOk;
}

size_t control_format_sys(char *buf, size_t len)
{
    int n = snprintf(buf, len, "SYS %d %s %d", control_wifi_rssi(), g_apMode ? "ap" : "sta",
                     g_cameraOk ? 1 : 0);
    return (n < 0) ? 0 : ((size_t)n >= len ? len - 1 : (size_t)n);
}

size_t control_format_motors(char *buf, size_t len)
{
    int n = snprintf(buf, len, "MOTORS %d", stepper_is_enabled() ? 1 : 0);
    return (n < 0) ? 0 : ((size_t)n >= len ? len - 1 : (size_t)n);
}

size_t control_format_limit(char *buf, size_t len, stepper_axis_t axis, bool at_max)
{
    int n = snprintf(buf, len, "LIMIT %s %s",
                     axis == AXIS_PITCH ? "pitch" : "yaw", at_max ? "max" : "min");
    return (n < 0) ? 0 : ((size_t)n >= len ? len - 1 : (size_t)n);
}

// ------------------------------------------------------------------
// Photo store
// ------------------------------------------------------------------

static void slot_free(photo_slot_t *slot)
{
    if (slot->buf) {
        heap_caps_free(slot->buf);
    }
    memset(slot, 0, sizeof(*slot));
}

// Capture a frame and keep a copy. Returns the id, or -1 with *err set.
static int32_t photo_take(char ts[CONTROL_TS_LEN], const char **err)
{
    if (!s_photo_lock) {
        *err = "busy";
        return -1;
    }

    camera_fb_t *fb = esp_camera_fb_get();
    if (!fb) {
        *err = "camera";
        return -1;
    }
    if (fb->format != PIXFORMAT_JPEG || fb->len == 0) {
        esp_camera_fb_return(fb);
        *err = "camera";
        return -1;
    }

    if (xSemaphoreTake(s_photo_lock, PHOTO_LOCK_TIMEOUT) != pdTRUE) {
        esp_camera_fb_return(fb);
        *err = "busy";
        return -1;
    }

    int32_t id = s_next_id;
    photo_slot_t *slot = &s_slots[id % CONTROL_PHOTO_SLOTS];

    uint8_t *copy = (uint8_t *)heap_caps_malloc(fb->len, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!copy) {
        // Free the photo this one replaces anyway, then retry once.
        slot_free(slot);
        copy = (uint8_t *)heap_caps_malloc(fb->len, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    }
    if (!copy) {
        xSemaphoreGive(s_photo_lock);
        ESP_LOGE(TAG, "PHOTO: no PSRAM for %u bytes", (unsigned)fb->len);
        esp_camera_fb_return(fb);
        *err = "nomem";
        return -1;
    }

    size_t len = fb->len;
    memcpy(copy, fb->buf, len);
    esp_camera_fb_return(fb);

    slot_free(slot);
    slot->id  = id;
    slot->buf = copy;
    slot->len = len;
    control_timestamp(slot->ts);
    memcpy(ts, slot->ts, CONTROL_TS_LEN);
    s_next_id = (id >= INT32_MAX - 1) ? 1 : id + 1;

#if SAVE_PHOTOS_TO_SD
    if (!savePhotoToSD(copy, len)) {
        ESP_LOGE(TAG, "PHOTO %ld: SD save failed", (long)id);
    }
#endif

    xSemaphoreGive(s_photo_lock);
    led_set_status(LED_PHOTO_FLASH);
    return id;
}

bool control_photo_acquire(int32_t id, control_photo_t *out)
{
    if (!s_photo_lock || id <= 0) {
        return false;
    }
    if (xSemaphoreTake(s_photo_lock, PHOTO_LOCK_TIMEOUT) != pdTRUE) {
        return false;
    }
    const photo_slot_t *slot = &s_slots[id % CONTROL_PHOTO_SLOTS];
    if (slot->id != id || !slot->buf) {
        xSemaphoreGive(s_photo_lock);
        return false;
    }
    out->buf = slot->buf;
    out->len = slot->len;
    memcpy(out->ts, slot->ts, CONTROL_TS_LEN);
    return true;
}

void control_photo_release(void)
{
    if (s_photo_lock) {
        xSemaphoreGive(s_photo_lock);
    }
}

// ------------------------------------------------------------------
// Dispatcher
// ------------------------------------------------------------------

void control_init(control_event_sink_t sink)
{
    s_sink = sink;
    if (!s_photo_lock) {
        s_photo_lock = xSemaphoreCreateMutex();
    }
}

#define MAX_ARGS 4

// True if cmd is name with the right argument count; flags a count mismatch.
static bool cmd_is(const char *cmd, const char *name, int argc, int nargs, bool *bad_args)
{
    if (strcmp(cmd, name) != 0) {
        return false;
    }
    if (argc != nargs) {
        *bad_args = true;
        return false;
    }
    return true;
}

int control_exec(const char *line, char *reply, size_t reply_len)
{
    char buf[CONTROL_LINE_MAX + 1];
    char *argv[MAX_ARGS];
    int argc = 0;

    reply[0] = '\0';
    if (!line) {
        line = "";
    }
    size_t n = strnlen(line, CONTROL_LINE_MAX + 1);
    if (n > CONTROL_LINE_MAX) {
        snprintf(reply, reply_len, "ERR ? too_long");
        return 0;
    }
    memcpy(buf, line, n);
    buf[n] = '\0';

    // Split at spaces (tolerates repeated spaces and a trailing CR/LF)
    char *save = NULL;
    for (char *tok = strtok_r(buf, " \t\r\n", &save); tok; tok = strtok_r(NULL, " \t\r\n", &save)) {
        if (argc == MAX_ARGS) {
            argc++;   // too many tokens
            break;
        }
        argv[argc++] = tok;
    }
    if (argc == 0) {
        snprintf(reply, reply_len, "ERR ? empty");
        return 0;
    }
    for (char *c = argv[0]; *c; c++) {
        *c = (char)toupper((unsigned char)*c);
    }
    const char *cmd = argv[0];

    bool bad_args = false;
#define IS(name, nargs) cmd_is(cmd, name, argc, nargs, &bad_args)

    if (IS("JOY", 3)) {
        float y, p;
        if (!parse_float(argv[1], &y) || !parse_float(argv[2], &p)) {
            snprintf(reply, reply_len, "ERR JOY value");
            return 0;
        }
        y = clampf(y, -1.0f, 1.0f);
        p = clampf(p, -1.0f, 1.0f);
        stepper_jog(y, p);
        return (y != 0.0f || p != 0.0f) ? CONTROL_F_JOY_ACTIVE : CONTROL_F_JOY_IDLE;
    }
    if (IS("PING", 1)) {
        snprintf(reply, reply_len, "OK PING");
        return 0;
    }
    if (IS("VERSION", 1)) {
        snprintf(reply, reply_len, "OK VERSION %s", FIRMWARE_VERSION);
        return 0;
    }
    if (IS("GOTO", 3)) {
        float y, p;
        if (!parse_float(argv[1], &y) || !parse_float(argv[2], &p)) {
            snprintf(reply, reply_len, "ERR GOTO value");
            return 0;
        }
        stepper_state_t sy, sp;
        stepper_get_state(AXIS_YAW, &sy);
        stepper_get_state(AXIS_PITCH, &sp);
        y = clampf(y, sy.min_deg, sy.max_deg);
        p = clampf(p, sp.min_deg, sp.max_deg);
        if (!stepper_is_enabled()) {
            snprintf(reply, reply_len, "ERR GOTO motors_off");
            return 0;
        }
        if (!stepper_goto_deg(y, p)) {
            snprintf(reply, reply_len, "ERR GOTO failed");
            return 0;
        }
        snprintf(reply, reply_len, "OK GOTO %.1f %.1f", round1(y), round1(p));
        return 0;
    }
    if (IS("HOME", 1)) {
        if (!stepper_is_enabled()) {
            snprintf(reply, reply_len, "ERR HOME motors_off");
            return 0;
        }
        snprintf(reply, reply_len, "%s", stepper_goto_deg(0.0f, 0.0f) ? "OK HOME" : "ERR HOME failed");
        return 0;
    }
    if (IS("STOP", 1)) {
        stepper_stop(AXIS_ALL);
        snprintf(reply, reply_len, "OK STOP");
        return 0;
    }
    if (IS("ZERO", 1)) {
        stepper_set_zero(AXIS_ALL);
        snprintf(reply, reply_len, "OK ZERO");
        return 0;
    }
    if (IS("RELEASE", 1)) {
        stepper_release(AXIS_ALL);
        snprintf(reply, reply_len, "OK RELEASE");
        return 0;
    }
    if (IS("HOLD", 2)) {
        if (strcmp(argv[1], "0") != 0 && strcmp(argv[1], "1") != 0) {
            snprintf(reply, reply_len, "ERR HOLD value");
            return 0;
        }
        bool hold = argv[1][0] == '1';
        stepper_set_hold(AXIS_YAW, hold);
        stepper_set_hold(AXIS_PITCH, hold);
        snprintf(reply, reply_len, "OK HOLD %d", hold ? 1 : 0);
        return 0;
    }
    if (IS("PHOTO", 1)) {
        char ts[CONTROL_TS_LEN];
        const char *err = "failed";
        int32_t id = photo_take(ts, &err);
        if (id < 0) {
            snprintf(reply, reply_len, "ERR PHOTO %s", err);
            return 0;
        }
        snprintf(reply, reply_len, "OK PHOTO %ld", (long)id);
        if (s_sink) {
            char ev[CONTROL_REPLY_MAX];
            snprintf(ev, sizeof(ev), "PHOTO %ld %s", (long)id, ts);
            s_sink(ev);
        }
        return 0;
    }
    if (IS("TIME", 2)) {
        char *end = NULL;
        errno = 0;
        long long v = strtoll(argv[1], &end, 10);
        if (end == argv[1] || *end != '\0' || errno != 0) {
            snprintf(reply, reply_len, "ERR TIME value");
            return 0;
        }
        if (v < CONTROL_TIME_VALID_FROM || v > INT32_MAX) {
            snprintf(reply, reply_len, "ERR TIME range");
            return 0;
        }
        struct timeval tv;
        tv.tv_sec = (time_t)v;
        tv.tv_usec = 0;
        if (settimeofday(&tv, NULL) != 0) {
            snprintf(reply, reply_len, "ERR TIME failed");
            return 0;
        }
        ESP_LOGI(TAG, "Clock set to %lld", v);
        snprintf(reply, reply_len, "OK TIME");
        return 0;
    }
    if (strcmp(cmd, "MOTORS") == 0 && (argc == 1 || argc == 2)) {
        if (argc == 2) {
            if (strcmp(argv[1], "0") != 0 && strcmp(argv[1], "1") != 0) {
                snprintf(reply, reply_len, "ERR MOTORS value");
                return 0;
            }
            bool en = argv[1][0] == '1';
            bool changed = en != stepper_is_enabled();
            stepper_set_enabled(en);
            if (changed && s_sink) {
                char ev[CONTROL_REPLY_MAX];
                control_format_motors(ev, sizeof(ev));
                s_sink(ev);
            }
        }
        snprintf(reply, reply_len, "OK MOTORS %d", stepper_is_enabled() ? 1 : 0);
        return 0;
    }
    if (IS("STATUS", 1)) {
        snprintf(reply, reply_len, "OK STATUS");
        return CONTROL_F_SEND_STATE;
    }
#undef IS

    snprintf(reply, reply_len, "ERR %.15s %s", cmd, bad_args ? "args" : "unknown");
    return 0;
}
