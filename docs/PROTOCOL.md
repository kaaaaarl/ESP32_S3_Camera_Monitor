# Control protocol

One protocol for every client: the web app (browser/phone), the ESP32-C3 remote and
`tools/board_test.py`. It is line-based ASCII, modelled on the serial protocol of the
`hardware_testing` stepper app, so it is trivial to send from a microcontroller.

Implementation: `control_protocol.cpp` (dispatcher, photo store), `app_httpd.cpp`
(transports).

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
| Camera sensor settings | `GET http://<host>/control?var=<name>&val=<int>` |
| Firmware update | `http://<host>:8080/update` |

`<host>` is `pantilt-cam.local` (mDNS) or the IP printed on the serial log. In hotspot
mode it is `192.168.4.1`.

**Auth** (when `ENABLE_AUTH = 1`): the same as every other HTTP endpoint. Either the
session cookie from the web login, or an HTTP Basic `Authorization` header (the C3 remote
and the test script send Basic auth on the WebSocket handshake / HTTP request). A
successful Basic login also authorizes the client IP for 14 days (that is how the
`<img>` stream on port 81 gets in).

- HTTP endpoints answer `401` (with `WWW-Authenticate: Basic`) when not authorized.
- `/ws`: esp_http_server completes the WebSocket upgrade before the firmware can look at
  the request, so an unauthorized client sees the connection **open and then close at
  once** with close code `1008` (no `HELLO`). The web app reacts by checking
  `/cmd?c=PING` and reloading the page (browser login dialog) on `401`.

## Message format

- One command per WebSocket text frame (or per `/cmd` request). Tokens are separated by
  spaces, numbers are decimal (`.` as the decimal point), command names are upper case
  (lower case is accepted too). A trailing `\r\n` is ignored.
- Max. line length 127 bytes. A longer WebSocket frame closes the connection; over `/cmd`
  it gets `ERR ? too_long`. Binary frames are ignored.
- Every command except `JOY` gets exactly one reply: `OK <CMD> [values…]` or
  `ERR <CMD> <reason>`. Over `/cmd` the reply is the response body (`text/plain`).
- `JOY` is fire-and-forget (it is sent at 10-20 Hz); it only replies `ERR JOY <reason>`
  on a malformed line. Over `/cmd` an accepted `JOY` returns an empty body.
- Error reasons: `unknown` (no such command), `args` (wrong number of arguments),
  `value` (not a number / not allowed), `range`, `failed`, plus the `PHOTO` reasons below.
  An empty line gets `ERR ? empty`.
- The board also sends unprompted **event** lines to every connected WebSocket client.
  A reply is always sent before the events it causes (e.g. `OK PHOTO 12` before
  `PHOTO 12 …`).

## Commands (client → board)

| Command | Meaning | Reply |
|---|---|---|
| `PING` | Liveness check | `OK PING` |
| `VERSION` | Firmware version | `OK VERSION <ver>` |
| `JOY <yaw> <pitch>` | Velocity control, each -1.0 … 1.0 (fraction of max speed, clamped). `0 0` decelerates to a stop. **Repeat at least every 200 ms while the stick is deflected**; after `JOY_TIMEOUT_MS` (500 ms) without an update the board stops by itself. When the WebSocket client that sent the last non-zero `JOY` disconnects, the board stops at once. Stops at the soft limits. | none |
| `GOTO <yaw_deg> <pitch_deg>` | Move to absolute axis angles (clamped to limits) | `OK GOTO <yaw_deg> <pitch_deg>` (clamped target, one decimal) |
| `HOME` | Same as `GOTO 0 0` | `OK HOME` |
| `STOP` | Decelerate both axes | `OK STOP` |
| `ZERO` | Current position becomes 0 / 0 | `OK ZERO` |
| `RELEASE` | De-energise the coils (ignored while moving) | `OK RELEASE` |
| `MOTORS [0\|1]` | Motors on/off (web app "Motor setup"). Without argument: query. Off = both axes halt at once, coils released, `JOY` is ignored and `GOTO`/`HOME` reply `ERR GOTO motors_off` / `ERR HOME motors_off`. Saved in flash, survives reboots. A change is broadcast as a `MOTORS` event. | `OK MOTORS <0\|1>` |
| `HOLD <0\|1>` | Keep coils energised when idle (both axes) | `OK HOLD <0\|1>` |
| `PHOTO` | Take a photo and keep it in RAM | `OK PHOTO <id>`, then the `PHOTO` event; `ERR PHOTO camera\|nomem\|busy` |
| `TIME <unix_seconds>` | Set the board clock (used when there is no NTP, e.g. hotspot mode). Must be ≥ 1704067200 (2024-01-01), else `ERR TIME range`. | `OK TIME` |
| `STATUS` | Request a `STATE` line now | `OK STATUS` followed by a `STATE` line to the requester only. Over `/cmd` the body has two lines: `OK STATUS\nSTATE …` |

## Events (board → all WebSocket clients)

| Event | Meaning |
|---|---|
| `HELLO <version>` | Sent once right after the WebSocket connects, followed by one `STATE` |
| `STATE <yaw_deg> <pitch_deg> <moving> <powered> <unix_seconds>` | Position report. `moving`/`powered` are bit masks (bit 0 = yaw, bit 1 = pitch). `unix_seconds` is 0 while the clock is not set (before 2024). Sent at 10 Hz while moving, 1 Hz when idle, and at once when a move starts or ends. Angles with one decimal. |
| `PHOTO <id> <YYYYMMDD_HHMMSS>` | A photo was taken (by any client, e.g. the remote). Clients that want it download `/photo?id=<id>`; the web app saves it as `IMG_<YYYYMMDD_HHMMSS>.jpg`. Timestamp in board local time (`TIMEZONE` in `config.h`), `00000000_000000` while the clock is not set. |
| `SYS <rssi_dbm> <sta\|ap> <camera>` | System health, on connect and every 5 s: Wi-Fi signal of the home network in dBm (0 in hotspot mode or when not connected; about -50 is excellent, below -80 the stream gets slow), Wi-Fi mode, camera found at boot (1/0). Without camera the board keeps running; `/stream` and `/capture` answer 503 and `PHOTO` replies `ERR PHOTO camera`. |
| `MOTORS <0\|1>` | Motors on/off. Sent after `HELLO`/`STATE` on connect and to all clients when it changes. |
| `LIMIT <axis> <min\|max>` | An axis hit a soft limit while jogging (`axis` = `yaw` or `pitch`) |

At most 5 WebSocket clients at a time; a further client is closed with code `1013`.
A vanished client (phone left the Wi-Fi) is dropped when TCP gives up on it or a send to
it blocks for more than 1 s. Clients should treat ~4 s without any line (there is a
`STATE` at least every second) as a dead connection and reconnect.

## Photos

- `PHOTO` captures one JPEG at the stream resolution and stores it in PSRAM. The board keeps
  the **last 4 photos**; older ids return 404. Ids start at 1 after every boot.
- `/photo?id=<id>` and `/capture` send `Content-Type: image/jpeg` and
  `Content-Disposition: attachment; filename="IMG_<YYYYMMDD_HHMMSS>.jpg"`.
- `/capture` is a fresh frame for direct download; it is not stored and sends no event.
- The image itself is not modified. The date/time overlay is drawn by the web app only.
- With `SAVE_PHOTOS_TO_SD = 1` the board also writes the photo to the TF card.

## Status JSON

`GET /status` returns e.g.
`{"version":"0.2.0-stepper","uptime":"01:02:03","time":1797512345,"ws_clients":1,"yaw":12.5,"pitch":-3.0,"moving":0,"powered":1,"framesize":10,"quality":10,…}`
(`time` 0 while the clock is not set; the rest are camera sensor settings).

## Example session

```
→ (connect ws://pantilt-cam.local/ws)
← HELLO 0.2.0-stepper
← STATE 0.0 0.0 0 0 0
→ TIME 1797512340
← OK TIME
→ JOY 0.5 0
→ JOY 0.5 0          (every 66-100 ms while held)
← STATE 3.2 0.0 1 1 1797512345
→ JOY 0 0
← STATE 7.9 0.0 0 1 1797512346
→ PHOTO
← OK PHOTO 12
← PHOTO 12 20261217_142233
```
