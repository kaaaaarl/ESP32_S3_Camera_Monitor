# Handoff: development setup and project state

Everything needed to pick this project up on another machine (or in a new Claude Code
session) and change the firmware or the web app. State as of 2026-12-18.

## 1. What this is

ESP32-S3 camera on a pan/tilt mount with two 28BYJ-48 steppers:

- Firmware (Arduino framework, built with PlatformIO) streams MJPEG video, takes photos,
  and drives yaw/pitch from a joystick.
- One web app (single HTML page, served by the board) for phone and PC.
- One line-based control protocol (`docs/PROTOCOL.md`) used by the web app, the planned
  ESP32-C3 remote and the Python tools.

| | |
|---|---|
| Repo | `https://github.com/kaaaaarl/ESP32_S3_Camera_Monitor` (fork of `Zhuwenqian/ESP32_S3_Camera_Monitor`) |
| Branch | `feature/stepper-pan-tilt` (not merged to `master`, no PR yet) |
| Board | diymore ESP32-S3-WROOM CAM, ESP32-S3-N16R8 (16 MB flash, 8 MB octal PSRAM), OV2640 |
| Motors | 2x 28BYJ-48 on ULN2003, yaw 3:1 and pitch 6:1 planetary gears, wiring in `docs/WIRING.md` |
| License | CC BY-NC-SA 3.0 (inherited): non-commercial, keep the attribution headers |

## 2. What you need

### Hardware

- The board, connected to the PC through the **TTL** USB-C port (CH340 USB-serial; shows
  up as `USB-SERIAL CH340 (COMx)`, here `COM4`). The **OTG** port is not used for flashing.
- The PC and the board in the same Wi-Fi network, for the HTTP/WebSocket tools and OTA.
- Optional: the motors wired as in `docs/WIRING.md` (all tests except the motion
  checks run without them).

### Software

| Tool | Why | Install |
|---|---|---|
| Git | clone, branches | <https://git-scm.com> |
| uv | Python 3.12 + all Python deps, including PlatformIO | <https://docs.astral.sh/uv/> (`winget install astral-sh.uv`) |
| CH340 driver | serial port for the TTL USB-C | Windows 10/11 usually installs it automatically |
| Firefox / Chrome | the web app | |
| VS Code (optional) | editor; PlatformIO IDE extension is **not** needed | |

You don't need the Arduino IDE. The sketch still opens there, but the ESP32 core and the
libraries are only set up for PlatformIO.

### Disk space

The PlatformIO ESP32 toolchain needs about **3-4 GB**, plus about 0.5 GB per build
folder. On the current PC drive C: is full, so both live on D: through two **user
environment variables**:

```
PLATFORMIO_CORE_DIR      = D:\3D\Firmware\platformio    (toolchains, frameworks, download cache)
PLATFORMIO_WORKSPACE_DIR = D:\3D\Firmware\workspace     (build output + libraries of this repo)
```

On a machine with enough space on C: leave them unset. PlatformIO then uses
`%USERPROFILE%\.platformio` and `.pio\` in the repo. Terminals opened before the
variables were set don't see them: open a new terminal.

## 3. Set up a clone

```powershell
git clone -b feature/stepper-pan-tilt https://github.com/kaaaaarl/ESP32_S3_Camera_Monitor.git
cd ESP32_S3_Camera_Monitor
copy secrets.h.example secrets.h     # then edit: Wi-Fi, hotspot password, web login
uv sync                              # Python 3.12 venv with platformio, pytest, requests, ...
uv run pio run                       # first run downloads the ESP32 toolchain (3-4 GB, ~10 min)
```

`secrets.h` is git-ignored: real credentials only go there, never into `secrets.h.example`.

## 4. Everyday commands

| Task | Command |
|---|---|
| Build | `uv run pio run` |
| Flash over USB | `uv run pio run -t upload --upload-port COM4` |
| Flash over Wi-Fi (OTA) | `curl -u admin:<password> --data-binary @<build dir>\esp32s3cam\firmware.bin http://<board-ip>:8080/update` (raw body POST, same login as the web app; the board reboots into the new image after ~3 s) |
| Serial log | `uv run pio device monitor` (115200 baud, opening it resets the board) |
| Offline tests (no board) | `uv run pytest -q` |
| Board test, camera only | `uv run python tools/board_test.py --serial COM4 --no-move` |
| Board test, everything (motors move!) | `uv run python tools/board_test.py --serial COM4` |
| Manual jog window | `uv run python tools/jog_gui.py --host <board-ip>` |
| Regenerate the web page header | `uv run python tools/compress_html.py web/index.html web_index_html_gz.h` then `uv run python tools/verify_gzip.py web_index_html_gz.h web/index.html` |

`<build dir>` is `%PLATFORMIO_WORKSPACE_DIR%\build` (here `D:\3D\Firmware\workspace\build`),
or `.pio\build` in the repo when the variable is not set.

The tools read the web login from `secrets.h`. The board prints its IP on the serial log;
`http://pantilt-cam.local` works where mDNS resolves. Without home Wi-Fi the board opens
its own hotspot (`AP_SSID` from `secrets.h`) at `http://192.168.4.1`.

## 5. Code map

| File | What it does |
|---|---|
| `ESP32_S3_Camera_Monitor.ino` | `setup()`: LED, auth, steppers, camera, Wi-Fi (home Wi-Fi, hotspot fallback), mDNS, NTP, HTTP servers, OTA |
| `config.h` | **All settings**: network mode, time zone, feature switches, camera size, pins, gear ratios, soft limits, speeds, coil hold, `MOTORS_ENABLED_DEFAULT` |
| `secrets.h` (local) | Wi-Fi, hotspot and web login |
| `stepper_control.h/.cpp` | Motor driver: one high-priority task on core 1 owns both AccelStepper objects and is woken by a one-shot hardware timer exactly when the next step is due. Other tasks only post commands into a queue. Motors on/off is stored in NVS. |
| `control_protocol.h/.cpp` | Command dispatcher shared by WebSocket and `/cmd`; photo store (last 4 photos in PSRAM) |
| `app_httpd.cpp` | HTTP server port 80 (`/`, `/ws`, `/cmd`, `/capture`, `/photo`, `/status`, camera settings) and port 81 (`/stream`); WebSocket client list, event broadcast, STATE ticker |
| `auth.h/.cpp` | Login: session cookie, IP authorization (for `<img>` stream) or HTTP Basic; off with `ENABLE_AUTH 0` |
| `ota_server.h/.cpp` | Firmware upload on port 8080 |
| `led_control.*` | WS2812 status LED (GPIO48) |
| `sd_read_write.*` | TF card photos/video (upstream code, switched off: `ENABLE_SD_CARD 0`) |
| `web/index.html` | Web app source (no external resources) → `web_index_html_gz.h` (generated, committed) |
| `camera_index*.h`, `temp_index.html` | Upstream camera page, no longer served at `/` |
| `docs/PROTOCOL.md` | The control protocol (commands, replies, events) |
| `docs/WEBAPP_FEATURES.md` | Web app scope: done / later |
| `docs/WIRING.md` | Pinout, cabling and power |
| `tools/board_test.py`, `tests/` | Hardware test script and its offline tests |
| `tools/jog_gui.py` | tkinter window for manual jogging |

## 6. How to make typical changes

- **Web app look or behaviour**: edit `web/index.html` → regenerate the header (section 4)
  → build → flash (OTA is fine). You can open `web/index.html` locally in the browser to
  check the layout; the stream and controls only work when the page comes from the board.
- **New protocol command**: add it in `control_exec()` (`control_protocol.cpp`), document it in
  `docs/PROTOCOL.md`, use it in `web/index.html`, and add any new event name to
  `EVENT_NAMES` in `tools/board_test.py`. Keep replies `OK <CMD> …` / `ERR <CMD> <reason>`.
- **Motor behaviour**: `config.h` for numbers (speed, acceleration, limits, gear, direction
  `YAW_INVERT` / `PITCH_INVERT`); `stepper_control.cpp` for logic. Never touch the
  AccelStepper objects outside the stepper task: post a `Cmd` instead.
- **Network / time zone / features**: `config.h`.
- After a change: `uv run pytest -q`, build, flash, `tools/board_test.py` (`--no-move` if
  the mechanics are not ready).

## 7. Working with Claude Code on this repo

- Open the repo folder in Claude Code (desktop app or CLI). `CLAUDE.md` / `AGENTS.md`
  load the Gortex code-graph instructions; the Gortex daemon is a local tool on this PC.
  Without it, Claude falls back to normal file tools.
- Claude needs: the board on USB (it flashes and reads the serial log itself), the board in
  the same network, `secrets.h` present, and on this PC the two `PLATFORMIO_*` variables
  (already set for the user account).
- Say whether the motors may move: the full board test moves both axes.

## 8. Current state and open items

Working and tested on the board (2026-12-18):

- Camera stream (XGA, about 10-12 fps), photos as downloads with timestamped names,
  digicam-style date/time overlay in the web app
- WebSocket control, joystick/keyboard/gamepad jog, HOME/ZERO/RELEASE, "Motor setup"
  (motors on/off, kept across reboots)
- Both motors move. `board_test.py` passes 14/14 with the motors wired.
- OTA upload over Wi-Fi
- Health reporting: `SYS <rssi> <sta|ap> <camera>` event every 5 s, Wi-Fi signal bars and
  "NO CAMERA" in the overlay, signal in `/status` and the serial log. Without a camera the
  board still boots (Wi-Fi, motors, web app) instead of stopping.

Open:

- **Axis directions not checked yet.** Joystick right should pan right and up should tilt
  up. If not, set `YAW_INVERT` / `PITCH_INVERT` to 1.
- **Buffer capacitors** (470-1000 µF per ULN2003 board) are not fitted yet. That matters
  when everything runs on USB power (`docs/WIRING.md`).
- Mechanical issues on the mount are being worked on.
- **Stream speed varies** (2026-12-18 afternoon: 0.3-1 fps, photos 0.7-6 s, ping up to 835 ms)
  although the signal is good (-55 to -58 dBm) and the camera reports no errors. Morning:
  10-12 fps with the same firmware. Most likely a busy/noisy 2.4 GHz channel; check the
  FRITZ!Box channel/neighbours, or compare in hotspot mode (`NET_MODE_AP`).
- Soft limits are relative to the power-on position (there are no end switches): power
  the mount up centred, or use ZERO.
- The "Firmware update" link in the web app menu opens `:8080/update` with a GET, which
  answers 405. OTA works with POST (curl, section 4); a small upload page is still missing.
- ESP32-C3 remote: not started. It should speak `docs/PROTOCOL.md` over WebSocket
  (`ws://<board>/ws`, Basic auth header).
- Later web app features: `docs/WEBAPP_FEATURES.md` → "Later".
- Branch not merged: open a PR `feature/stepper-pan-tilt` → `master` on the fork when
  the mechanics are settled.
