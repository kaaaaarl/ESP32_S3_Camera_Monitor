# Web app features

Kept deliberately small. One page, works on phone (portrait and landscape) and PC.

## Now (v0.2)

- [ ] Live stream fills the screen (MJPEG from port 81)
- [ ] Digicam-style overlay on the stream: date and time (board clock), yaw/pitch angles.
      Drawn by the page only, the image itself is not changed.
- [ ] On-screen joystick for yaw/pitch (touch + mouse), sends `JOY` at ~15 Hz, stops on release
- [ ] Photo button: takes a photo and downloads it to the phone/PC as `IMG_<YYYYMMDD_HHMMSS>.jpg`
- [ ] Photos taken from the ESP32-C3 remote are downloaded too (on `PHOTO` events, optional toggle)
- [ ] Home / Zero / Release buttons
- [ ] Keyboard control on PC (arrow keys / WASD = jog, Space = photo)
- [ ] Physical gamepad via the browser Gamepad API (left stick = jog, A = photo)
- [ ] Connection indicator (WebSocket connected / reconnecting), auto-reconnect
- [ ] Sends the phone/PC clock to the board on connect (`TIME`) when the board has no NTP time
- [ ] Login when `ENABLE_AUTH = 1` (existing login flow)

## Later

- [ ] Settings page: switch home Wi-Fi / hotspot at runtime (stored in NVS), Wi-Fi credentials
- [ ] Speed slider / fine mode
- [ ] Stream resolution and quality selector
- [ ] Saved positions (presets)
- [ ] Video recording to SD / download
- [ ] Timestamp burned into the photo itself
