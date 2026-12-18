/**********************************************************************
  Filename    : Camera Web Server / 摄像头Web服务器
  Description : The camera images captured by ESP32S3 are displayed on web page.
                ESP32S3采集的摄像头图像在网页上显示。
                支持功能 / Supported Features:
                1. Web端实时视频流显示 / Real-time video streaming on Web
                2. Web端控制拍照并保存到SD卡 / Web-controlled photo capture and save to SD card
                3. SD卡文件系统支持 / SD card file system support
                4. 系统运行时长显示 / System uptime display
                5. 视频录制功能（AVI格式，MJPEG编码）/ Video recording (AVI format, MJPEG encoding)
                6. 视频自动分段录制（2分钟一段）/ Auto-segmented video recording (2 minutes per segment)
                7. 启动时自动开始录制 / Auto-start recording on boot
                8. 时间戳文件名（YYYYMMDDHHMM格式，年月日时分）/ Timestamp filename (YYYYMMDDHHMM format)
                9. SD卡空间自动清理（动态阈值，每次清理释放约2GB空间）/ Auto SD card cleanup (dynamic threshold, frees ~2GB per cleanup)
                10. NTP时间同步功能 / NTP time synchronization
                11. HTTP Basic Authentication认证 / HTTP Basic Authentication
                12. OTA升级功能 / OTA upgrade function
                13. WS2812B LED状态指示 / WS2812B LED status indication
  Auther      : Zhu Wenqian
  Modification: 2026-02-04
  Fork changes : 2026-12 stepper pan/tilt (28BYJ-48), WebSocket control,
                 home Wi-Fi + hotspot, config.h / secrets.h
  
  代码来源 / Code Source:
  - 基于Freenove ESP32-S3 Camera Example修改 / Modified from Freenove ESP32-S3 Camera Example
  - 集成Espressif CameraWebServer (Apache License 2.0) / Integrated Espressif CameraWebServer
  
  许可证 / License: Creative Commons Attribution-NonCommercial-ShareAlike 3.0 Unported License (CC BY-NC-SA 3.0)
  详情 / Details: https://creativecommons.org/licenses/by-nc-sa/3.0/
  
  重要限制 / Important Restrictions:
  - 禁止商业用途 / Commercial use prohibited
  - 必须保留原作者署名 / Must retain original author attribution
  - 衍生作品必须使用相同许可证 / Derivative works must use same license
**********************************************************************/
#include "esp_camera.h"
#include <WiFi.h>
#include <ESPmDNS.h>
#include <time.h>
#include "config.h"
#include "sd_read_write.h"
#include "auth.h"
#include "stepper_control.h"
#include "ota_server.h"
#include "led_control.h"

// Camera model: the diymore ESP32-S3-WROOM CAM uses the ESP32-S3-EYE pinout.
#define CAMERA_MODEL_ESP32S3_EYE // Has PSRAM / 有PSRAM
#include "camera_pins.h"

// 运行时长统计 / Uptime counter
unsigned long startTime = 0;

// true when the board runs its own hotspot (AP mode or STA fallback)
bool g_apMode = false;

// false when the camera was not found at boot (loose ribbon cable, ...).
// The board then keeps running without it: Wi-Fi, motors and web app stay up.
bool g_cameraOk = false;

void startCameraServer();
void videoRecordTask(void *pvParameters);

// 获取运行时长（秒）/ Get uptime in seconds
unsigned long getUptimeSeconds() {
  return (millis() - startTime) / 1000;
}

// Start the own hotspot. Clients reach the board at http://192.168.4.1
static void startHotspot() {
  WiFi.disconnect(true);
  WiFi.mode(WIFI_AP);
  WiFi.softAP(AP_SSID, AP_PASSWORD, AP_CHANNEL, 0, AP_MAX_CLIENTS);
  g_apMode = true;
  Serial.printf("[WiFi] Hotspot '%s' started, IP %s\n", AP_SSID, WiFi.softAPIP().toString().c_str());
}

// Join home Wi-Fi; fall back to the hotspot if it is not reachable.
static void startNetwork() {
#if NET_MODE == NET_MODE_AP
  startHotspot();
#else
  WiFi.mode(WIFI_STA);
  WiFi.setHostname(MDNS_HOSTNAME);
  WiFi.begin(WIFI_SSID, WIFI_PASSWORD);
  WiFi.setSleep(false);
  Serial.printf("[WiFi] Connecting to '%s'", WIFI_SSID);
  unsigned long t0 = millis();
  while (WiFi.status() != WL_CONNECTED && millis() - t0 < WIFI_CONNECT_TIMEOUT_MS) {
    delay(250);
    Serial.print(".");
  }
  Serial.println();
  if (WiFi.status() == WL_CONNECTED) {
    Serial.printf("[WiFi] Connected, IP %s, signal %d dBm\n", WiFi.localIP().toString().c_str(), WiFi.RSSI());
  } else {
#if WIFI_AP_FALLBACK
    Serial.println("[WiFi] Home Wi-Fi not reachable, falling back to hotspot");
    startHotspot();
#else
    Serial.println("[WiFi] Home Wi-Fi not reachable, will keep retrying in background");
    WiFi.setAutoReconnect(true);
#endif
  }
#endif
  WiFi.setSleep(false);
  if (MDNS.begin(MDNS_HOSTNAME)) {
    MDNS.addService("http", "tcp", 80);
    Serial.printf("[mDNS] http://%s.local\n", MDNS_HOSTNAME);
  }
}

void setup() {
  Serial.begin(115200);
  Serial.setDebugOutput(true);
  Serial.println();
  Serial.printf("ESP32-S3 pan/tilt camera, firmware %s\n", FIRMWARE_VERSION);

  // 初始化LED / Initialize LED
  led_init();
  led_set_status(LED_INIT_SLOW_FLASH);

  // 初始化认证模块 / Initialize authentication module
  if(!auth_init()) {
    Serial.println("Failed to initialize auth module / 认证模块初始化失败");
  }

  // Stepper pan/tilt (coils start released, position 0 = power-on position)
  if(stepper_init()) {
    Serial.println("Steppers initialized / 步进电机初始化完成");
  } else {
    Serial.println("Failed to initialize steppers / 步进电机初始化失败");
  }

  // 记录启动时间 / Record start time
  startTime = millis();

  camera_config_t config;
  config.ledc_channel = LEDC_CHANNEL_0;
  config.ledc_timer = LEDC_TIMER_0;
  config.pin_d0 = Y2_GPIO_NUM;
  config.pin_d1 = Y3_GPIO_NUM;
  config.pin_d2 = Y4_GPIO_NUM;
  config.pin_d3 = Y5_GPIO_NUM;
  config.pin_d4 = Y6_GPIO_NUM;
  config.pin_d5 = Y7_GPIO_NUM;
  config.pin_d6 = Y8_GPIO_NUM;
  config.pin_d7 = Y9_GPIO_NUM;
  config.pin_xclk = XCLK_GPIO_NUM;
  config.pin_pclk = PCLK_GPIO_NUM;
  config.pin_vsync = VSYNC_GPIO_NUM;
  config.pin_href = HREF_GPIO_NUM;
  config.pin_sccb_sda = SIOD_GPIO_NUM;
  config.pin_sccb_scl = SIOC_GPIO_NUM;
  config.pin_pwdn = PWDN_GPIO_NUM;
  config.pin_reset = RESET_GPIO_NUM;
  config.xclk_freq_hz = 20000000;
  config.frame_size = CAMERA_FRAMESIZE;
  config.pixel_format = PIXFORMAT_JPEG; // for streaming / 用于流媒体 / 用于流媒体
  config.grab_mode = CAMERA_GRAB_WHEN_EMPTY;
  config.fb_location = CAMERA_FB_IN_PSRAM;
  config.jpeg_quality = 12;
  config.fb_count = 1;
  
  // if PSRAM IC present, init with SVGA resolution and higher JPEG quality / 如果有PSRAM，使用SVGA分辨率和更高的JPEG质量
  // for larger pre-allocated frame buffer. / 以获得更大的预分配帧缓冲区。
  // 如果有PSRAM，使用SVGA分辨率和更高的JPEG质量
  // 以获得更大的预分配帧缓冲区。
  if(psramFound()){
    config.jpeg_quality = CAMERA_JPEG_QUALITY;
    config.fb_count = 2;
    config.grab_mode = CAMERA_GRAB_LATEST;
  } else {
    // Limit the frame size when PSRAM is not available / 没有PSRAM时限制帧大小
    // 没有PSRAM时限制帧大小
    config.frame_size = FRAMESIZE_QVGA;
    config.fb_location = CAMERA_FB_IN_DRAM;
  }

  // camera init / 摄像头初始化 / 摄像头初始化
  // A failed init cleans up after itself, so one retry is safe (the probe
  // sometimes fails right after a reset).
  esp_err_t err = esp_camera_init(&config);
  if (err != ESP_OK) {
    Serial.printf("Camera init failed (0x%x), retrying once...\n", err);
    delay(500);
    err = esp_camera_init(&config);
  }
  if (err != ESP_OK) {
    // Keep going without camera: Wi-Fi, motors and the web app still work and
    // report the problem (SYS event, /status), instead of a silent board.
    Serial.printf("Camera init failed with error 0x%x: check the camera ribbon cable. "
                  "Continuing without camera.\n", err);
    led_set_status(LED_CAMERA_ERROR);
  } else {
    g_cameraOk = true;
    // 摄像头初始化成功，设置LED为就绪状态 / Camera init successful, set LED to ready status
    led_set_status(LED_CAMERA_READY);

    sensor_t * s = esp_camera_sensor_get();
    // initial sensors are flipped vertically and colors are a bit saturated / 初始传感器垂直翻转，颜色有点饱和
    if (s) {
      s->set_vflip(s, 1); // flip it back / 翻转回来
      s->set_brightness(s, 1); // up the brightness just a bit / 稍微提高亮度
      s->set_saturation(s, 0); // lower the saturation / 降低饱和度
    }
  }
  
  startNetwork();

  // Time: Germany by default (config.h). SNTP syncs in the background; no blocking wait,
  // so the board also starts without internet (hotspot mode). Clients can push their
  // clock with the TIME command.
  configTzTime(TIMEZONE, NTP_SERVER_1, NTP_SERVER_2);

#if ENABLE_SD_CARD
  Serial.println("Initializing SD card... / 初始化SD卡...");
  if(!sdmmcInit()){
    Serial.println("SD card initialization failed / SD卡初始化失败");
    led_set_status(LED_SD_ERROR);
  } else {
    initPhotoDir();
    int cleanedFiles = cleanInvalidVideoFiles();
    if(cleanedFiles > 0){
      Serial.printf("Cleaned up %d invalid video file(s)\n", cleanedFiles);
    }
  }
#endif

#if ENABLE_SD_CARD && ENABLE_VIDEO_RECORDING
  if(startVideoRecording(20, 1024, 768)){
    Serial.println("Video recording started / 视频录制启动成功");
    int *fpsParam = (int*)malloc(sizeof(int));
    *fpsParam = 20;
    xTaskCreate(videoRecordTask, "video_record", 4096, fpsParam, 5, NULL);
  }
#endif

  startCameraServer();

#if ENABLE_OTA
  ota_init();
#endif

  IPAddress ip = g_apMode ? WiFi.softAPIP() : WiFi.localIP();
  Serial.printf("%s Open http://%s or http://%s.local\n", g_cameraOk ? "Camera Ready!" : "Ready WITHOUT CAMERA!",
                ip.toString().c_str(), MDNS_HOSTNAME);
}

// 视频录制任务 / Video recording task / Video recording task / Video recording task
void videoRecordTask(void *pvParameters) {
  camera_fb_t *fb = NULL;
  int fps = *((int*)pvParameters);
  int delayMs = 1000 / fps;
  
  Serial.printf("Video recording task started, FPS: %d / 视频录制任务已启动，帧率: %d\n", fps);
  
  while(isRecordingVideo()) {
    // 获取摄像头帧 / Get camera frame / Get camera frame
    fb = esp_camera_fb_get();
    if(!fb) {
      Serial.println("Camera capture failed during recording / 录制过程中摄像头捕获失败");
      vTaskDelay(pdMS_TO_TICKS(delayMs));
      continue;
    }
    
    // 写入视频帧 / Write video frame / Write video frame
    if(!writeVideoFrame(fb->buf, fb->len)) {
      Serial.println("Failed to write video frame / 写入视频帧失败");
    }
    
    // 释放帧缓冲区 / Release frame buffer / Release frame buffer
    esp_camera_fb_return(fb);
    
    // 延迟以控制帧率 / Delay to control frame rate / Delay to control frame rate
    vTaskDelay(pdMS_TO_TICKS(delayMs));
  }
  
  Serial.println("Video recording task stopped / 视频录制任务已停止");
  free(pvParameters);
  vTaskDelete(NULL);
}

void loop() {
  delay(1000);

  // Wi-Fi signal in the serial log once a minute (weak signal = slow stream)
  static unsigned long last_rssi = 0;
  if (!g_apMode && millis() - last_rssi >= 60000) {
    last_rssi = millis();
    if (WiFi.status() == WL_CONNECTED) {
      Serial.printf("[WiFi] signal %d dBm\n", WiFi.RSSI());
    } else {
      Serial.println("[WiFi] not connected");
    }
  }

  // 每小时清理一次过期会话 / Clean up expired sessions every hour
  static unsigned long last_cleanup = 0;
  unsigned long current_time = millis();
  if(current_time - last_cleanup >= 3600000) {
    uint32_t cleaned = auth_cleanup_expired_sessions();
    if(cleaned > 0) {
      Serial.printf("Cleaned up %u expired sessions\n", cleaned);
    }
    last_cleanup = current_time;
  }
}
