# Web app features

Kept deliberately small. One page, works on phone (portrait and landscape) and PC.
Source: `web/index.html` (no external resources, so it works in hotspot mode without
internet). After editing it, regenerate the header the firmware serves:

```
uv run python tools/compress_html.py web/index.html web_index_html_gz.h
uv run python tools/verify_gzip.py web_index_html_gz.h web/index.html
```

## Now (v0.2)

- [x] Live stream fills the screen (MJPEG from port 81)
- [x] Digicam-style overlay on the stream: date and time (board clock), yaw/pitch angles.
      Drawn by the page only, the image itself is not changed.
- [x] On-screen joystick for yaw/pitch (touch + mouse), sends `JOY` at ~15 Hz, stops on release
- [x] Photo button: takes a photo and downloads it to the phone/PC as `IMG_<YYYYMMDD_HHMMSS>.jpg`
- [x] Photos taken from the ESP32-C3 remote are downloaded too (on `PHOTO` events, optional toggle)
- [x] Home / Zero / Release buttons
- [x] Wi-Fi signal bars + dBm in the overlay (red when weak), "NO CAMERA" notice when the camera was not found
- [x] "Motor setup" dropdown (MOTOR button): motors on/off; joystick and HOME/ZERO/REL greyed out while off
- [x] Keyboard control on PC (arrow keys / WASD = jog, Shift = full speed, Space = photo)
- [x] Physical gamepad via the browser Gamepad API (left stick = jog, A = photo)
- [x] Connection indicator (WebSocket connected / reconnecting), auto-reconnect
- [x] Sends the phone/PC clock to the board on connect (`TIME`) when the board has no NTP time
- [x] Login when `ENABLE_AUTH = 1` (existing login flow)

Notes:

- Overlay: top left connection dot (green = connected, blinking amber = connecting) and
  angles `Y+012.3° P-004.0°`; bottom right date/time. The time comes from the board
  (`STATE`), the browser clock is used while the board clock is not set.
- Login is the browser's HTTP Basic dialog on `/` (as before). If the WebSocket keeps
  being closed right after connecting, the page checks `/cmd?c=PING` and reloads on `401`
  to bring the dialog back.
- Photo download uses fetch → blob → `<a download>`. iOS Safari may show the image
  instead of saving it. Without a WebSocket connection the photo button falls back to
  `/capture`.
- The Gamepad API may be unavailable on plain `http://` in some browsers (secure-context
  restriction); the rest of the page works regardless.
- Zero asks for confirmation (it moves the soft limits).

## Later

- [ ] Settings page: switch home Wi-Fi / hotspot at runtime (stored in NVS), Wi-Fi credentials
- [ ] Speed slider / fine mode
- [ ] Stream resolution and quality selector
- [ ] Saved positions (presets)
- [ ] Video recording to SD / download
- [ ] Timestamp burned into the photo itself
