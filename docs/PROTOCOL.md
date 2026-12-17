# Control protocol

One protocol for every client: the web app (browser/phone), the ESP32-C3 remote and
`tools/board_test.py`. It is line-based ASCII, modelled on the serial protocol of the
`hardware_testing` stepper app, so it is trivial to send from a microcontroller.

## Addresses

| What | URL |
|---|---|
| Web app | `http://<host>/` |
| Control (WebSocket) | `ws://<host>/ws` |
| Control (HTTP fallback) | `GET http://<host>/cmd?c=<url-encoded command line>` |
| Live stream (MJPEG) | `http://<host>:81/stream` |
| Photo (fresh JPEG, download) | `GET http://<host>/capture` |
| Photo taken via `PHOTO` | `GET http://<host>/photo?id=<id>` |
| Status (JSON) | `GET http://<host>/status` |
| Firmware update | `http://<host>:8080/update` |

`<host>` is `pantilt-cam.local` (mDNS) or the IP printed on the serial log. In hotspot
mode it is `192.168.4.1`.

**Auth** (when `ENABLE_AUTH = 1`): the same as every other HTTP endpoint. Either the
session cookie from the web login, or an HTTP Basic `Authorization` header (the C3 remote
and the test script send Basic auth on the WebSocket handshake / HTTP request).

## Message format

- One command per WebSocket text frame (or per `/cmd` request). Tokens are separated by
  single spaces, numbers are decimal (`.` as the decimal point), command names are upper
  case.
- Every command except `JOY` gets exactly one reply: `OK <CMD> [values…]` or
  `ERR <CMD> <reason>`. Over `/cmd` the reply is the response body (`text/plain`).
- `JOY` is fire-and-forget (it is sent at 10-20 Hz); it only replies `ERR JOY <reason>`
  on a malformed line.
- The board also sends unprompted **event** lines to every connected WebSocket client.

## Commands (client → board)

| Command | Meaning | Reply |
|---|---|---|
| `PING` | Liveness check | `OK PING` |
| `VERSION` | Firmware version | `OK VERSION <ver>` |
| `JOY <yaw> <pitch>` | Velocity control, each -1.0 … 1.0 (fraction of max speed). `0 0` decelerates to a stop. **Repeat at least every 200 ms while the stick is deflected**; after `JOY_TIMEOUT_MS` (500 ms) without an update the board stops by itself. Stops at the soft limits. | none |
| `GOTO <yaw_deg> <pitch_deg>` | Move to absolute axis angles (clamped to limits) | `OK GOTO <yaw_deg> <pitch_deg>` (clamped target) |
| `HOME` | Same as `GOTO 0 0` | `OK HOME` |
| `STOP` | Decelerate both axes | `OK STOP` |
| `ZERO` | Current position becomes 0 / 0 | `OK ZERO` |
| `RELEASE` | De-energise the coils (ignored while moving) | `OK RELEASE` |
| `HOLD <0\|1>` | Keep coils energised when idle (both axes) | `OK HOLD <0\|1>` |
| `PHOTO` | Take a photo and keep it in RAM | `OK PHOTO <id>` |
| `TIME <unix_seconds>` | Set the board clock (used when there is no NTP, e.g. hotspot mode). | `OK TIME` |
| `STATUS` | Request a `STATE` line now | `OK STATUS` followed by a `STATE` event |

## Events (board → all WebSocket clients)

| Event | Meaning |
|---|---|
| `HELLO <version>` | Sent once right after the WebSocket connects |
| `STATE <yaw_deg> <pitch_deg> <moving> <powered> <unix_seconds>` | Position report. `moving`/`powered` are bit masks (bit 0 = yaw, bit 1 = pitch). `unix_seconds` is 0 while the clock is not set. Sent at 10 Hz while moving, 1 Hz when idle. Angles with one decimal. |
| `PHOTO <id> <YYYYMMDD_HHMMSS>` | A photo was taken (by any client, e.g. the remote). Clients that want it download `/photo?id=<id>`; the web app saves it as `IMG_<YYYYMMDD_HHMMSS>.jpg`. Timestamp is `00000000_000000` while the clock is not set. |
| `LIMIT <axis> <min\|max>` | An axis hit a soft limit while jogging (`axis` = `yaw` or `pitch`) |

## Photos

- `PHOTO` captures one JPEG at the stream resolution and stores it in PSRAM. The board keeps
  the **last 4 photos**; older ids return 404.
- `/photo?id=<id>` and `/capture` send `Content-Type: image/jpeg` and
  `Content-Disposition: attachment; filename="IMG_<YYYYMMDD_HHMMSS>.jpg"`.
- The image itself is not modified. The date/time overlay is drawn by the web app only.
- With `SAVE_PHOTOS_TO_SD = 1` the board also writes the photo to the TF card.

## Example session

```
→ (connect ws://pantilt-cam.local/ws)
← HELLO 0.2.0-stepper
→ JOY 0.5 0
→ JOY 0.5 0          (every 100 ms while held)
← STATE 3.2 0.0 1 1 1797512345
→ JOY 0 0
← STATE 7.9 0.0 0 1 1797512346
→ PHOTO
← OK PHOTO 12
← PHOTO 12 20261217_142233
```
