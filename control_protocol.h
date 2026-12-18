/**********************************************************************
  Filename    : control_protocol.h
  Description : Transport-independent dispatcher for the line-based control
                protocol (docs/PROTOCOL.md). Used by the WebSocket endpoint
                (/ws) and the HTTP fallback (/cmd) in app_httpd.cpp; a serial
                or ESP-NOW transport can reuse it unchanged.

  Also owns the photo store: PHOTO copies the current camera frame into
  PSRAM and keeps the last CONTROL_PHOTO_SLOTS photos, addressed by id.

  Threading   : control_exec() and the photo functions may be called from
                any task. The photo store is protected by a mutex.
**********************************************************************/
#ifndef CONTROL_PROTOCOL_H
#define CONTROL_PROTOCOL_H

#include <stddef.h>
#include <stdint.h>
#include <stdbool.h>
#include "stepper_control.h"

// Number of photos kept in PSRAM (older ids return 404)
#ifndef CONTROL_PHOTO_SLOTS
#define CONTROL_PHOTO_SLOTS 4
#endif

// Longest accepted command line (without terminator)
#define CONTROL_LINE_MAX   127
// Buffer size that fits every reply / event line
#define CONTROL_REPLY_MAX  96
// "YYYYMMDD_HHMMSS" + terminator
#define CONTROL_TS_LEN     16

// Board clock counts as "set" from 2024-01-01 00:00:00 UTC on
#define CONTROL_TIME_VALID_FROM 1704067200L

// Flags returned by control_exec()
#define CONTROL_F_SEND_STATE  0x01  // follow the reply with a STATE line to the requester (STATUS)
#define CONTROL_F_JOY_ACTIVE  0x02  // a JOY with a non-zero deflection was accepted
#define CONTROL_F_JOY_IDLE    0x04  // a JOY 0 0 was accepted

/** Receives event lines (e.g. "PHOTO 3 20261217_142233") for all clients. */
typedef void (*control_event_sink_t)(const char *line);

/** Create the photo store lock and register the event sink (may be NULL). */
void control_init(control_event_sink_t sink);

/**
 * Execute one command line. The reply ("OK ..." / "ERR ...") is written to
 * reply; it is an empty string when there is nothing to send (accepted JOY).
 * Returns CONTROL_F_* flags.
 */
int control_exec(const char *line, char *reply, size_t reply_len);

/** "STATE <yaw> <pitch> <moving> <powered> <unix>"; returns the length. */
size_t control_format_state(char *buf, size_t len);

/** "LIMIT <yaw|pitch> <min|max>"; returns the length. */
// Wi-Fi signal of the home network in dBm (0 in hotspot mode / not connected).
int control_wifi_rssi(void);

// Camera found at boot.
bool control_camera_ok(void);

// "SYS <rssi_dbm> <sta|ap> <camera 0|1>" event line.
size_t control_format_sys(char *buf, size_t len);

// "MOTORS <0|1>" event line (motors on/off).
size_t control_format_motors(char *buf, size_t len);

size_t control_format_limit(char *buf, size_t len, stepper_axis_t axis, bool at_max);

/** Unix seconds, 0 while the clock is not set. */
uint32_t control_unix_time(void);

/** Local time as YYYYMMDD_HHMMSS, "00000000_000000" while the clock is not set. */
void control_timestamp(char out[CONTROL_TS_LEN]);

/** A stored photo. Valid until control_photo_release(). */
typedef struct {
    const uint8_t *buf;
    size_t         len;
    char           ts[CONTROL_TS_LEN];
} control_photo_t;

/**
 * Look up photo <id> and lock the store. Returns false (store not locked)
 * if the id is unknown or was overwritten. Call control_photo_release()
 * after sending it.
 */
bool control_photo_acquire(int32_t id, control_photo_t *out);
void control_photo_release(void);

#endif // CONTROL_PROTOCOL_H
