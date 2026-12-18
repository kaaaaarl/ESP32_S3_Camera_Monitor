// Copyright 2015-2016 Espressif Systems (Shanghai) PTE LTD
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.
// You may obtain a copy of the License at
//
//     http://www.apache.org/licenses/LICENSE-2.0
//
// Unless required by applicable law or agreed to in writing, software
// distributed under the License is distributed on an "AS IS" BASIS,
// WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
// See the License for the specific language governing permissions and
// limitations under the License.
/**********************************************************************
  Filename    : app_httpd.cpp
  Description : HTTP servers of the pan/tilt camera (see docs/PROTOCOL.md).

  Port 80 (camera_httpd):
    /          web app (source web/index.html -> web_index_html_gz.h)
    /ws        WebSocket control channel (line protocol, events to all clients)
    /cmd       HTTP fallback: GET /cmd?c=<url-encoded command line>
    /capture   fresh JPEG as a download
    /photo     photo taken via PHOTO: GET /photo?id=<id>
    /status    camera/system status (JSON)
    /control   camera sensor settings: GET /control?var=<name>&val=<int>
  Port 81 (stream_httpd):
    /stream    MJPEG stream

  Every endpoint checks auth_verify() (session cookie, IP authorization or
  HTTP Basic auth; always succeeds with ENABLE_AUTH = 0).

  WebSocket clients: the fds of authenticated /ws connections are kept in
  s_ws_fds. They are added in the handshake call of ws_handler and removed
  in the server's close_fn or when a send fails, all in the httpd task.
  Events from other tasks are handed over with httpd_queue_work(), so every
  WebSocket send happens in the httpd task.
**********************************************************************/

#include <ctype.h>
#include <stdlib.h>
#include <string.h>

#include "esp_http_server.h"
#include "esp_timer.h"
#include "esp_camera.h"
#include "img_converters.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "sdkconfig.h"

#include "config.h"
#include "web_index_html_gz.h"
#include "auth.h"
#include "control_protocol.h"
#include "stepper_control.h"
#include "led_control.h"
#if SAVE_PHOTOS_TO_SD
#include "sd_read_write.h"
#endif
// After the Arduino headers: lwip's INADDR_NONE macro clashes with IPAddress.h
#include "lwip/sockets.h"

#ifndef CONFIG_HTTPD_WS_SUPPORT
#error "CONFIG_HTTPD_WS_SUPPORT is required for the /ws control channel"
#endif

static const char *TAG = "httpd";

// Max. simultaneous WebSocket clients (phone, PC, remote, test script, ...)
#ifndef CONTROL_WS_MAX_CLIENTS
#define CONTROL_WS_MAX_CLIENTS 5
#endif

// STATE broadcast periods
#define STATE_PERIOD_MOVING_US  100000   // 10 Hz
#define STATE_PERIOD_IDLE_US   1000000   // 1 Hz
#define STATE_TASK_TICK_MS          50
#define SYS_PERIOD_US          5000000   // SYS (Wi-Fi signal, camera) every 5 s

#define PART_BOUNDARY "123456789000000000000987654321"
static const char *_STREAM_CONTENT_TYPE = "multipart/x-mixed-replace;boundary=" PART_BOUNDARY;
static const char *_STREAM_BOUNDARY = "\r\n--" PART_BOUNDARY "\r\n";
static const char *_STREAM_PART = "Content-Type: image/jpeg\r\nContent-Length: %u\r\nX-Timestamp: %d.%06d\r\n\r\n";

httpd_handle_t stream_httpd = NULL;
httpd_handle_t camera_httpd = NULL;

// ===================================================================
// WebSocket client list
// ===================================================================

static portMUX_TYPE s_ws_mux = portMUX_INITIALIZER_UNLOCKED;
static int s_ws_fds[CONTROL_WS_MAX_CLIENTS];
static int s_ws_count = 0;
// fd of the client whose last JOY was non-zero (-1 = none). httpd task only.
static int s_joy_fd = -1;

static void ws_list_init(void)
{
    for (int i = 0; i < CONTROL_WS_MAX_CLIENTS; i++) {
        s_ws_fds[i] = -1;
    }
    s_ws_count = 0;
}

static bool ws_add(int fd)
{
    bool ok = false;
    portENTER_CRITICAL(&s_ws_mux);
    for (int i = 0; i < CONTROL_WS_MAX_CLIENTS; i++) {
        if (s_ws_fds[i] == fd) {   // already listed (should not happen)
            ok = true;
            break;
        }
    }
    for (int i = 0; !ok && i < CONTROL_WS_MAX_CLIENTS; i++) {
        if (s_ws_fds[i] < 0) {
            s_ws_fds[i] = fd;
            s_ws_count++;
            ok = true;
        }
    }
    portEXIT_CRITICAL(&s_ws_mux);
    return ok;
}

// httpd task only (close_fn, send errors).
static void ws_remove(int fd)
{
    bool removed = false;
    portENTER_CRITICAL(&s_ws_mux);
    for (int i = 0; i < CONTROL_WS_MAX_CLIENTS; i++) {
        if (s_ws_fds[i] == fd) {
            s_ws_fds[i] = -1;
            s_ws_count--;
            removed = true;
        }
    }
    portEXIT_CRITICAL(&s_ws_mux);

    if (removed) {
        ESP_LOGI(TAG, "WS client fd %d gone", fd);
    }
    // The client that was jogging disappeared: stop now instead of waiting
    // for JOY_TIMEOUT_MS.
    if (fd == s_joy_fd) {
        s_joy_fd = -1;
        stepper_jog(0.0f, 0.0f);
    }
}

static int ws_snapshot(int *fds)
{
    int n = 0;
    portENTER_CRITICAL(&s_ws_mux);
    for (int i = 0; i < CONTROL_WS_MAX_CLIENTS; i++) {
        if (s_ws_fds[i] >= 0) {
            fds[n++] = s_ws_fds[i];
        }
    }
    portEXIT_CRITICAL(&s_ws_mux);
    return n;
}

static int ws_client_count(void)
{
    portENTER_CRITICAL(&s_ws_mux);
    int n = s_ws_count;
    portEXIT_CRITICAL(&s_ws_mux);
    return n;
}

// Session close callback of the port-80 server. It runs before the fd is
// closed (and can be reused), for every session. With a custom close_fn the
// server does not close the socket itself.
static void camera_httpd_close_fn(httpd_handle_t hd, int fd)
{
    (void)hd;
    ws_remove(fd);
    close(fd);
}

static esp_err_t ws_send_frame(httpd_req_t *req, httpd_ws_type_t type, const uint8_t *data, size_t len)
{
    httpd_ws_frame_t frame;
    memset(&frame, 0, sizeof(frame));
    frame.final = true;
    frame.type = type;
    frame.payload = (uint8_t *)data;
    frame.len = len;
    return httpd_ws_send_frame(req, &frame);
}

// Send a text frame from within ws_handler (synchronous, httpd task).
static esp_err_t ws_send_text(httpd_req_t *req, const char *text)
{
    return ws_send_frame(req, HTTPD_WS_TYPE_TEXT, (const uint8_t *)text, strlen(text));
}

// Detect dead peers (phone left the Wi-Fi) within ~10 s and keep a stalled
// client from blocking the httpd task for long.
static void ws_tune_socket(int fd)
{
    int on = 1;
    setsockopt(fd, SOL_SOCKET, SO_KEEPALIVE, &on, sizeof(on));
#if defined(TCP_KEEPIDLE) && defined(TCP_KEEPINTVL) && defined(TCP_KEEPCNT)
    int idle = 5, intvl = 2, cnt = 3;
    setsockopt(fd, IPPROTO_TCP, TCP_KEEPIDLE, &idle, sizeof(idle));
    setsockopt(fd, IPPROTO_TCP, TCP_KEEPINTVL, &intvl, sizeof(intvl));
    setsockopt(fd, IPPROTO_TCP, TCP_KEEPCNT, &cnt, sizeof(cnt));
#endif
    struct timeval tv;
    tv.tv_sec = 1;
    tv.tv_usec = 0;
    setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
}

// ---- Broadcast (any task -> httpd task) ----------------------------

typedef struct {
    size_t len;
    char text[CONTROL_REPLY_MAX];
} ws_msg_t;

// Runs in the httpd task.
static void ws_broadcast_work(void *arg)
{
    ws_msg_t *msg = (ws_msg_t *)arg;
    int fds[CONTROL_WS_MAX_CLIENTS];
    int n = ws_snapshot(fds);

    for (int i = 0; i < n; i++) {
        int fd = fds[i];
        if (httpd_ws_get_fd_info(camera_httpd, fd) != HTTPD_WS_CLIENT_WEBSOCKET) {
            ws_remove(fd);   // closed, or fd now belongs to a plain HTTP request
            continue;
        }
        httpd_ws_frame_t frame;
        memset(&frame, 0, sizeof(frame));
        frame.final = true;
        frame.type = HTTPD_WS_TYPE_TEXT;
        frame.payload = (uint8_t *)msg->text;
        frame.len = msg->len;
        if (httpd_ws_send_frame_async(camera_httpd, fd, &frame) != ESP_OK) {
            ESP_LOGW(TAG, "WS send to fd %d failed, closing", fd);
            ws_remove(fd);
            httpd_sess_trigger_close(camera_httpd, fd);
        }
    }
    free(msg);
}

// Queue a line for all WebSocket clients. Safe from any task.
static void ws_broadcast(const char *line)
{
    if (!camera_httpd || ws_client_count() == 0) {
        return;
    }
    ws_msg_t *msg = (ws_msg_t *)malloc(sizeof(ws_msg_t));
    if (!msg) {
        return;
    }
    strlcpy(msg->text, line, sizeof(msg->text));
    msg->len = strlen(msg->text);
    if (httpd_queue_work(camera_httpd, ws_broadcast_work, msg) != ESP_OK) {
        free(msg);
    }
}

// ---- STATE / LIMIT broadcaster ---------------------------------------

// Bit 0/1 = yaw min/max, bit 2/3 = pitch min/max. Set in the stepper task.
static uint32_t s_limit_pending = 0;

static void on_stepper_limit(stepper_axis_t axis, bool at_max)
{
    uint32_t bit = 1u << ((axis == AXIS_PITCH ? 2 : 0) + (at_max ? 1 : 0));
    __atomic_fetch_or(&s_limit_pending, bit, __ATOMIC_RELAXED);
}

static void state_task(void *arg)
{
    (void)arg;
    TickType_t wake = xTaskGetTickCount();
    int64_t last_state = 0;
    int64_t last_sys = 0;
    bool was_moving = false;
    char line[CONTROL_REPLY_MAX];

    for (;;) {
        vTaskDelayUntil(&wake, pdMS_TO_TICKS(STATE_TASK_TICK_MS));

        uint32_t limits = __atomic_exchange_n(&s_limit_pending, 0, __ATOMIC_RELAXED);
        for (int b = 0; b < 4; b++) {
            if (limits & (1u << b)) {
                control_format_limit(line, sizeof(line), (b & 2) ? AXIS_PITCH : AXIS_YAW, (b & 1) != 0);
                ws_broadcast(line);
            }
        }

        if (ws_client_count() == 0) {
            continue;
        }
        bool moving = stepper_is_moving();
        int64_t now = esp_timer_get_time();
        int64_t period = moving ? STATE_PERIOD_MOVING_US : STATE_PERIOD_IDLE_US;
        // Also report at once when a move starts or ends (final position).
        if (moving != was_moving || now - last_state >= period) {
            control_format_state(line, sizeof(line));
            ws_broadcast(line);
            last_state = now;
        }
        was_moving = moving;
        if (now - last_sys >= SYS_PERIOD_US) {
            control_format_sys(line, sizeof(line));
            ws_broadcast(line);
            last_sys = now;
        }
    }
}

// ===================================================================
// Helpers
// ===================================================================

static bool authorized(httpd_req_t *req, const char *what)
{
    auth_result_t r = auth_verify(req);
    if (r != AUTH_SUCCESS) {
        ESP_LOGW(TAG, "%s: authentication failed (%d)", what, r);
        return false;
    }
    return true;
}

// In-place URL decoding ('+' = space, %XX).
static void url_decode(char *s)
{
    char *out = s;
    for (char *in = s; *in; in++) {
        if (*in == '+') {
            *out++ = ' ';
        } else if (*in == '%' && isxdigit((unsigned char)in[1]) && isxdigit((unsigned char)in[2])) {
            char hex[3] = {in[1], in[2], 0};
            *out++ = (char)strtol(hex, NULL, 16);
            in += 2;
        } else {
            *out++ = *in;
        }
    }
    *out = '\0';
}

// Get a URL-decoded query parameter. False if missing or too long.
static bool get_query_param(httpd_req_t *req, const char *key, char *val, size_t val_len)
{
    char query[3 * CONTROL_LINE_MAX + 8];
    size_t qlen = httpd_req_get_url_query_len(req);
    if (qlen == 0 || qlen >= sizeof(query) ||
        httpd_req_get_url_query_str(req, query, sizeof(query)) != ESP_OK ||
        httpd_query_key_value(query, key, val, val_len) != ESP_OK) {
        return false;
    }
    url_decode(val);
    return true;
}

static esp_err_t send_jpeg_download(httpd_req_t *req, const uint8_t *buf, size_t len, const char *ts)
{
    char disposition[64];
    snprintf(disposition, sizeof(disposition), "attachment; filename=\"IMG_%s.jpg\"", ts);
    httpd_resp_set_type(req, "image/jpeg");
    httpd_resp_set_hdr(req, "Content-Disposition", disposition);
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    return httpd_resp_send(req, (const char *)buf, len);
}

// ===================================================================
// Handlers (port 80)
// ===================================================================

static esp_err_t index_handler(httpd_req_t *req)
{
    if (!authorized(req, "/")) {
        return auth_send_401(req);   // browser shows its login dialog
    }
    httpd_resp_set_type(req, "text/html");
    httpd_resp_set_hdr(req, "Content-Encoding", "gzip");
    httpd_resp_set_hdr(req, "Cache-Control", "no-cache");
    return httpd_resp_send(req, (const char *)web_index_html_gz, WEB_INDEX_HTML_GZ_LEN);
}

static esp_err_t ws_handler(httpd_req_t *req)
{
    int fd = httpd_req_to_sockfd(req);

    if (req->method == HTTP_GET) {
        // Handshake. esp_http_server has already sent "101 Switching
        // Protocols" at this point, so a rejected client is closed with a
        // close frame right after the upgrade.
        if (!authorized(req, "/ws")) {
            static const uint8_t policy[2] = {1008 >> 8, 1008 & 0xFF};
            ws_send_frame(req, HTTPD_WS_TYPE_CLOSE, policy, sizeof(policy));
            return ESP_FAIL;
        }
        if (!ws_add(fd)) {
            ESP_LOGW(TAG, "WS: too many clients");
            static const uint8_t again[2] = {1013 >> 8, 1013 & 0xFF};
            ws_send_frame(req, HTTPD_WS_TYPE_CLOSE, again, sizeof(again));
            return ESP_FAIL;
        }
        ws_tune_socket(fd);
        ESP_LOGI(TAG, "WS client fd %d connected", fd);

        char line[CONTROL_REPLY_MAX];
        snprintf(line, sizeof(line), "HELLO %s", FIRMWARE_VERSION);
        esp_err_t ret = ws_send_text(req, line);
        if (ret == ESP_OK) {
            control_format_state(line, sizeof(line));
            ret = ws_send_text(req, line);
        }
        if (ret == ESP_OK) {
            control_format_motors(line, sizeof(line));
            ret = ws_send_text(req, line);
        }
        if (ret == ESP_OK) {
            control_format_sys(line, sizeof(line));
            ret = ws_send_text(req, line);
        }
        return ret;   // on error the session is closed -> close_fn removes fd
    }

    // A data frame on an established connection (control frames are
    // answered by the server itself).
    httpd_ws_frame_t frame;
    uint8_t buf[CONTROL_LINE_MAX + 1];
    memset(&frame, 0, sizeof(frame));
    esp_err_t ret = httpd_ws_recv_frame(req, &frame, 0);   // length only
    if (ret != ESP_OK) {
        return ret;
    }
    if (frame.len > CONTROL_LINE_MAX) {
        ESP_LOGW(TAG, "WS: frame too long (%u), closing", (unsigned)frame.len);
        return ESP_FAIL;
    }
    frame.payload = buf;
    if (frame.len > 0) {
        ret = httpd_ws_recv_frame(req, &frame, frame.len);
        if (ret != ESP_OK) {
            return ret;
        }
    }
    buf[frame.len] = '\0';
    if (frame.type != HTTPD_WS_TYPE_TEXT) {
        return ESP_OK;
    }

    char reply[CONTROL_REPLY_MAX];
    int flags = control_exec((const char *)buf, reply, sizeof(reply));
    if (flags & CONTROL_F_JOY_ACTIVE) {
        s_joy_fd = fd;
    } else if ((flags & CONTROL_F_JOY_IDLE) && s_joy_fd == fd) {
        s_joy_fd = -1;
    }
    if (reply[0]) {
        ret = ws_send_text(req, reply);
    }
    if (ret == ESP_OK && (flags & CONTROL_F_SEND_STATE)) {
        control_format_state(reply, sizeof(reply));
        ret = ws_send_text(req, reply);
    }
    return ret;
}

static esp_err_t cmd_handler(httpd_req_t *req)
{
    if (!authorized(req, "/cmd")) {
        return auth_send_401(req);
    }
    char line[3 * CONTROL_LINE_MAX + 1];   // still URL-encoded when read
    httpd_resp_set_type(req, "text/plain");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    if (!get_query_param(req, "c", line, sizeof(line))) {
        httpd_resp_set_status(req, "400 Bad Request");
        return httpd_resp_sendstr(req, "ERR ? usage");
    }

    char body[2 * CONTROL_REPLY_MAX];
    int flags = control_exec(line, body, CONTROL_REPLY_MAX);
    if (flags & (CONTROL_F_JOY_ACTIVE | CONTROL_F_JOY_IDLE)) {
        s_joy_fd = -1;   // no connection to watch; JOY_TIMEOUT_MS applies
    }
    if (flags & CONTROL_F_SEND_STATE) {
        size_t n = strlen(body);
        body[n++] = '\n';
        control_format_state(body + n, sizeof(body) - n);
    }
    return httpd_resp_sendstr(req, body);
}

static esp_err_t capture_handler(httpd_req_t *req)
{
    if (!authorized(req, "/capture")) {
        return auth_send_401(req);
    }
    if (!control_camera_ok()) {
        httpd_resp_set_status(req, "503 Service Unavailable");
        httpd_resp_set_type(req, "text/plain");
        return httpd_resp_sendstr(req, "camera not available");
    }
    camera_fb_t *fb = esp_camera_fb_get();
    if (!fb || fb->format != PIXFORMAT_JPEG) {
        ESP_LOGE(TAG, "Camera capture failed");
        if (fb) {
            esp_camera_fb_return(fb);
        }
        return httpd_resp_send_500(req);
    }
    led_set_status(LED_PHOTO_FLASH);

#if SAVE_PHOTOS_TO_SD
    if (!savePhotoToSD(fb->buf, fb->len)) {
        ESP_LOGE(TAG, "Failed to save photo to SD card");
    }
#endif

    char ts[CONTROL_TS_LEN];
    control_timestamp(ts);
    esp_err_t res = send_jpeg_download(req, fb->buf, fb->len, ts);
    esp_camera_fb_return(fb);
    return res;
}

static esp_err_t photo_handler(httpd_req_t *req)
{
    if (!authorized(req, "/photo")) {
        return auth_send_401(req);
    }
    char id_str[12];
    char *end = NULL;
    long id = 0;
    if (get_query_param(req, "id", id_str, sizeof(id_str))) {
        id = strtol(id_str, &end, 10);
    }
    control_photo_t photo;
    if (id <= 0 || !end || *end != '\0' || !control_photo_acquire((int32_t)id, &photo)) {
        return httpd_resp_send_404(req);
    }
    esp_err_t res = send_jpeg_download(req, photo.buf, photo.len, photo.ts);
    control_photo_release();
    return res;
}

extern bool g_apMode;   // ESP32_S3_Camera_Monitor.ino

static esp_err_t status_handler(httpd_req_t *req)
{
    if (!authorized(req, "/status")) {
        return auth_send_401(req);
    }

    char json[640];
    extern unsigned long getUptimeSeconds();
    unsigned long uptime = getUptimeSeconds();
    stepper_state_t y, p;
    stepper_get_state(AXIS_YAW, &y);
    stepper_get_state(AXIS_PITCH, &p);

    int n = snprintf(json, sizeof(json),
                     "{\"version\":\"%s\",\"uptime\":\"%02lu:%02lu:%02lu\",\"time\":%lu,"
                     "\"ws_clients\":%d,\"yaw\":%.1f,\"pitch\":%.1f,\"moving\":%d,\"powered\":%d,\"motors\":%d,"
                     "\"camera\":%d,\"rssi\":%d,\"wifi\":\"%s\"",
                     FIRMWARE_VERSION, uptime / 3600, (uptime % 3600) / 60, uptime % 60,
                     (unsigned long)control_unix_time(), ws_client_count(),
                     y.deg, p.deg, (y.moving ? 1 : 0) | (p.moving ? 2 : 0),
                     (y.powered ? 1 : 0) | (p.powered ? 2 : 0), stepper_is_enabled() ? 1 : 0,
                     control_camera_ok() ? 1 : 0, control_wifi_rssi(), g_apMode ? "ap" : "sta");
    sensor_t *s = esp_camera_sensor_get();
    if (s && n > 0 && (size_t)n < sizeof(json)) {
        n += snprintf(json + n, sizeof(json) - n,
                      ",\"framesize\":%u,\"quality\":%u,\"brightness\":%d,\"contrast\":%d,"
                      "\"saturation\":%d,\"hmirror\":%u,\"vflip\":%u,\"awb\":%u,\"aec\":%u,\"agc\":%u",
                      (unsigned)s->status.framesize, (unsigned)s->status.quality,
                      (int)s->status.brightness, (int)s->status.contrast, (int)s->status.saturation,
                      (unsigned)s->status.hmirror, (unsigned)s->status.vflip,
                      (unsigned)s->status.awb, (unsigned)s->status.aec, (unsigned)s->status.agc);
    }
    if (n <= 0 || (size_t)n >= sizeof(json) - 1) {
        return httpd_resp_send_500(req);
    }
    json[n++] = '}';
    json[n] = '\0';
    httpd_resp_set_type(req, "application/json");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    return httpd_resp_send(req, json, n);
}

// Camera sensor settings: /control?var=<name>&val=<int>
static esp_err_t control_handler(httpd_req_t *req)
{
    if (!authorized(req, "/control")) {
        return auth_send_401(req);
    }
    char variable[32];
    char value[16];
    if (!get_query_param(req, "var", variable, sizeof(variable)) ||
        !get_query_param(req, "val", value, sizeof(value))) {
        return httpd_resp_send_404(req);
    }

    int val = atoi(value);
    sensor_t *s = esp_camera_sensor_get();
    int res = 0;
    if (!s) {
        res = -1;
    } else if (!strcmp(variable, "framesize")) {
        if (s->pixformat == PIXFORMAT_JPEG) {
            res = s->set_framesize(s, (framesize_t)val);
        }
    }
    else if (!strcmp(variable, "quality"))        res = s->set_quality(s, val);
    else if (!strcmp(variable, "contrast"))       res = s->set_contrast(s, val);
    else if (!strcmp(variable, "brightness"))     res = s->set_brightness(s, val);
    else if (!strcmp(variable, "saturation"))     res = s->set_saturation(s, val);
    else if (!strcmp(variable, "gainceiling"))    res = s->set_gainceiling(s, (gainceiling_t)val);
    else if (!strcmp(variable, "colorbar"))       res = s->set_colorbar(s, val);
    else if (!strcmp(variable, "awb"))            res = s->set_whitebal(s, val);
    else if (!strcmp(variable, "agc"))            res = s->set_gain_ctrl(s, val);
    else if (!strcmp(variable, "aec"))            res = s->set_exposure_ctrl(s, val);
    else if (!strcmp(variable, "hmirror"))        res = s->set_hmirror(s, val);
    else if (!strcmp(variable, "vflip"))          res = s->set_vflip(s, val);
    else if (!strcmp(variable, "awb_gain"))       res = s->set_awb_gain(s, val);
    else if (!strcmp(variable, "agc_gain"))       res = s->set_agc_gain(s, val);
    else if (!strcmp(variable, "aec_value"))      res = s->set_aec_value(s, val);
    else if (!strcmp(variable, "aec2"))           res = s->set_aec2(s, val);
    else if (!strcmp(variable, "dcw"))            res = s->set_dcw(s, val);
    else if (!strcmp(variable, "bpc"))            res = s->set_bpc(s, val);
    else if (!strcmp(variable, "wpc"))            res = s->set_wpc(s, val);
    else if (!strcmp(variable, "raw_gma"))        res = s->set_raw_gma(s, val);
    else if (!strcmp(variable, "lenc"))           res = s->set_lenc(s, val);
    else if (!strcmp(variable, "special_effect")) res = s->set_special_effect(s, val);
    else if (!strcmp(variable, "wb_mode"))        res = s->set_wb_mode(s, val);
    else if (!strcmp(variable, "ae_level"))       res = s->set_ae_level(s, val);
    else {
        ESP_LOGI(TAG, "Unknown control variable: %s", variable);
        res = -1;
    }

    if (res < 0) {
        return httpd_resp_send_500(req);
    }
    return httpd_resp_send(req, NULL, 0);
}

// ===================================================================
// Stream (port 81)
// ===================================================================

static esp_err_t stream_handler(httpd_req_t *req)
{
    if (!authorized(req, "/stream")) {
        // Close the connection: an <img> would otherwise keep it open.
        httpd_resp_set_status(req, "401 Unauthorized");
        httpd_resp_set_hdr(req, "WWW-Authenticate", "Basic realm=\"ESP32 Camera\"");
        httpd_resp_set_hdr(req, "Connection", "close");
        return httpd_resp_send(req, NULL, 0);
    }
    if (!control_camera_ok()) {
        httpd_resp_set_status(req, "503 Service Unavailable");
        httpd_resp_set_type(req, "text/plain");
        httpd_resp_set_hdr(req, "Connection", "close");
        return httpd_resp_sendstr(req, "camera not available");
    }

    camera_fb_t *fb = NULL;
    struct timeval _timestamp;
    esp_err_t res = ESP_OK;
    size_t _jpg_buf_len = 0;
    uint8_t *_jpg_buf = NULL;
    char part_buf[128];

    res = httpd_resp_set_type(req, _STREAM_CONTENT_TYPE);
    if (res != ESP_OK) {
        return res;
    }
    httpd_resp_set_hdr(req, "Access-Control-Allow-Origin", "*");
    httpd_resp_set_hdr(req, "X-Framerate", "60");

    while (true) {
        fb = esp_camera_fb_get();
        if (!fb) {
            ESP_LOGE(TAG, "Camera capture failed");
            res = ESP_FAIL;
        } else {
            _timestamp.tv_sec = fb->timestamp.tv_sec;
            _timestamp.tv_usec = fb->timestamp.tv_usec;
            if (fb->format != PIXFORMAT_JPEG) {
                bool jpeg_converted = frame2jpg(fb, 80, &_jpg_buf, &_jpg_buf_len);
                esp_camera_fb_return(fb);
                fb = NULL;
                if (!jpeg_converted) {
                    ESP_LOGE(TAG, "JPEG compression failed");
                    res = ESP_FAIL;
                }
            } else {
                _jpg_buf_len = fb->len;
                _jpg_buf = fb->buf;
            }
        }
        if (res == ESP_OK) {
            res = httpd_resp_send_chunk(req, _STREAM_BOUNDARY, strlen(_STREAM_BOUNDARY));
        }
        if (res == ESP_OK) {
            int hlen = snprintf(part_buf, sizeof(part_buf), _STREAM_PART, (unsigned)_jpg_buf_len,
                                (int)_timestamp.tv_sec, (int)_timestamp.tv_usec);
            res = httpd_resp_send_chunk(req, part_buf, hlen);
        }
        if (res == ESP_OK) {
            res = httpd_resp_send_chunk(req, (const char *)_jpg_buf, _jpg_buf_len);
        }
        if (fb) {
            esp_camera_fb_return(fb);
            fb = NULL;
            _jpg_buf = NULL;
        } else if (_jpg_buf) {
            free(_jpg_buf);
            _jpg_buf = NULL;
        }
        if (res != ESP_OK) {
            break;
        }
    }
    return res;
}

// ===================================================================
// Start
// ===================================================================

void startCameraServer()
{
    httpd_config_t config = HTTPD_DEFAULT_CONFIG();
    const size_t default_stack = config.stack_size;
    config.max_uri_handlers = 12;
    config.close_fn = camera_httpd_close_fn;
    config.stack_size = 8192;   // auth + command buffers + printf with floats in one handler

    httpd_uri_t index_uri = {};
    index_uri.uri = "/";
    index_uri.method = HTTP_GET;
    index_uri.handler = index_handler;

    httpd_uri_t ws_uri = {};
    ws_uri.uri = "/ws";
    ws_uri.method = HTTP_GET;
    ws_uri.handler = ws_handler;
    ws_uri.is_websocket = true;

    httpd_uri_t cmd_uri = {};
    cmd_uri.uri = "/cmd";
    cmd_uri.method = HTTP_GET;
    cmd_uri.handler = cmd_handler;

    httpd_uri_t capture_uri = {};
    capture_uri.uri = "/capture";
    capture_uri.method = HTTP_GET;
    capture_uri.handler = capture_handler;

    httpd_uri_t photo_uri = {};
    photo_uri.uri = "/photo";
    photo_uri.method = HTTP_GET;
    photo_uri.handler = photo_handler;

    httpd_uri_t status_uri = {};
    status_uri.uri = "/status";
    status_uri.method = HTTP_GET;
    status_uri.handler = status_handler;

    httpd_uri_t control_uri = {};
    control_uri.uri = "/control";
    control_uri.method = HTTP_GET;
    control_uri.handler = control_handler;

    httpd_uri_t stream_uri = {};
    stream_uri.uri = "/stream";
    stream_uri.method = HTTP_GET;
    stream_uri.handler = stream_handler;

    ws_list_init();
    control_init(ws_broadcast);

    ESP_LOGI(TAG, "Starting web server on port: '%d'", config.server_port);
    if (httpd_start(&camera_httpd, &config) == ESP_OK) {
        httpd_register_uri_handler(camera_httpd, &index_uri);
        httpd_register_uri_handler(camera_httpd, &ws_uri);
        httpd_register_uri_handler(camera_httpd, &cmd_uri);
        httpd_register_uri_handler(camera_httpd, &capture_uri);
        httpd_register_uri_handler(camera_httpd, &photo_uri);
        httpd_register_uri_handler(camera_httpd, &status_uri);
        httpd_register_uri_handler(camera_httpd, &control_uri);

        stepper_set_limit_callback(on_stepper_limit);
        if (xTaskCreate(state_task, "ws_state", 3072, NULL, tskIDLE_PRIORITY + 2, NULL) != pdPASS) {
            ESP_LOGE(TAG, "Failed to start the STATE task");
        }
    } else {
        ESP_LOGE(TAG, "Failed to start web server");
    }

    config.server_port += 1;
    config.ctrl_port += 1;
    config.close_fn = NULL;   // default close for the stream server
    config.stack_size = default_stack;
    ESP_LOGI(TAG, "Starting stream server on port: '%d'", config.server_port);
    if (httpd_start(&stream_httpd, &config) == ESP_OK) {
        httpd_register_uri_handler(stream_httpd, &stream_uri);
    }
}
