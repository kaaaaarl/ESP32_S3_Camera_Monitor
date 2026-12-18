/**********************************************************************
  Filename    : config.h
  Description : Central configuration for the stepper pan/tilt camera.
                Board: diymore ESP32-S3-WROOM CAM (ESP32-S3-N16R8, OV2640).
                Credentials live in secrets.h (not committed, copy secrets.h.example).
**********************************************************************/
#ifndef CONFIG_H
#define CONFIG_H

#if __has_include("secrets.h")
#include "secrets.h"
#else
#error "secrets.h missing: copy secrets.h.example to secrets.h and fill in your Wi-Fi credentials"
#endif

#define FIRMWARE_VERSION "0.2.0-stepper"

// ===================================================================
// Network
// ===================================================================
#define NET_MODE_STA 0   // join home Wi-Fi (default)
#define NET_MODE_AP  1   // open own hotspot

#ifndef NET_MODE
#define NET_MODE NET_MODE_STA
#endif

// In STA mode: open the hotspot instead if the home Wi-Fi is not reachable.
#define WIFI_AP_FALLBACK          1
#define WIFI_CONNECT_TIMEOUT_MS   15000

// Hotspot settings (AP_PASSWORD comes from secrets.h, min. 8 chars)
#define AP_CHANNEL                6
#define AP_MAX_CLIENTS            4      // phone + remote + PC + spare

// mDNS name: http://pantilt-cam.local
#define MDNS_HOSTNAME             "pantilt-cam"

// ===================================================================
// Time (POSIX TZ string). Default: Germany (CET/CEST).
// ===================================================================
#define TIMEZONE                  "CET-1CEST,M3.5.0,M10.5.0/3"
#define NTP_SERVER_1              "pool.ntp.org"
#define NTP_SERVER_2              "time.nist.gov"

// ===================================================================
// Features
// ===================================================================
#define ENABLE_AUTH               1   // HTTP login (session / Basic auth)
#define ENABLE_OTA                1   // firmware upload on port 8080
#define ENABLE_SD_CARD            0   // mount TF card at boot
#define SAVE_PHOTOS_TO_SD         0   // also store photos on SD (needs ENABLE_SD_CARD)
#define ENABLE_VIDEO_RECORDING    0   // SD video recording (AVI), later feature

// ===================================================================
// Camera
// ===================================================================
#define CAMERA_FRAMESIZE          FRAMESIZE_XGA   // 1024x768 stream + photo
#define CAMERA_JPEG_QUALITY       10              // 0-63, lower = better

// ===================================================================
// Steppers: 28BYJ-48 on ULN2003, AccelStepper HALF4WIRE
// Pins are IN1, IN2, IN3, IN4 of the ULN2003 board.
// ===================================================================
#define YAW_PIN_IN1      1
#define YAW_PIN_IN2      2    // also drives the onboard "LED ON" LED (flickers while moving)
#define YAW_PIN_IN3      42
#define YAW_PIN_IN4      41

#define PITCH_PIN_IN1    47
#define PITCH_PIN_IN2    21
#define PITCH_PIN_IN3    14
#define PITCH_PIN_IN4    3    // strapping pin (JTAG select), harmless with default eFuses

// Half-steps per revolution of the 28BYJ-48 output shaft (internal 64:1 gearbox)
#define MOTOR_HALFSTEPS_PER_REV   4096.0f

// External planetary gears between motor shaft and axis
#define YAW_GEAR_RATIO            3.0f
#define PITCH_GEAR_RATIO          6.0f

// Flip direction if an axis moves the wrong way
#define YAW_INVERT                0
#define PITCH_INVERT              0

// Soft limits in axis degrees, relative to the power-on position (= 0)
#define YAW_MIN_DEG              -170.0f
#define YAW_MAX_DEG               170.0f
#define PITCH_MIN_DEG             -60.0f
#define PITCH_MAX_DEG              60.0f

// Motor speed in half-steps/s (28BYJ-48 loses steps above ~1000)
#define STEPPER_MAX_SPEED         900.0f
#define STEPPER_ACCEL             1500.0f   // half-steps/s^2

// Coil power when idle: 0 = release coils after a move (cool, gearbox holds), 1 = hold
#define YAW_HOLD_WHEN_IDLE        0
#define PITCH_HOLD_WHEN_IDLE      0
#define STEPPER_RELEASE_DELAY_MS  300

// Motors on/off at first boot. Afterwards the setting from the web app
// (MOTORS command) is stored in flash (NVS) and survives reboots.
#define MOTORS_ENABLED_DEFAULT    1

// Joystick safety: stop jogging if no JOY update arrives within this time
#define JOY_TIMEOUT_MS            500

#endif // CONFIG_H
