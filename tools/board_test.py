"""Hardware test for the ESP32-S3 stepper pan/tilt camera.

Usage:
  uv run python tools/board_test.py [--host pantilt-cam.local] [--user U --password P]
                                    [--serial COM4] [--no-move] [--only NAME[,NAME]] [-v]

Runs the checks below against a running board (protocol: docs/PROTOCOL.md) and prints
PASS / FAIL / SKIP for each, then a summary. Exit code 1 if any check failed.

  serial       (only with --serial) reset the board, read the boot log, find the IP
  http         GET /status
  capture      GET /capture -> JPEG + Content-Disposition IMG_<date>_<time>.jpg
  stream       MJPEG stream on port 81 for ~3 s: frames, fps, average size
  ws           WebSocket /ws: HELLO, PING, VERSION, STATUS + STATE
  cmd          HTTP fallback /cmd?c=PING
  time         clock set (TIME <now> if the board reports 0)
  photo        PHOTO -> OK PHOTO <id> + PHOTO event, GET /photo?id=<id>
  jog_yaw      JOY on the yaw axis: direction, other axis still, stops      (moves!)
  jog_pitch    same for pitch                                               (moves!)
  joy_timeout  a single JOY must stop by itself after JOY_TIMEOUT_MS        (moves!)
  goto         GOTO 10 5, then HOME                                         (moves!)
  limits       GOTO +-999 is clamped to the soft limits from config.h      (moves!)
  park         HOME + RELEASE, runs automatically after any motion check

Credentials default to AUTH_USERNAME / AUTH_PASSWORD from secrets.h in the repo root
(else secrets.h.example). Watch the camera during the motion checks: the firmware runs
open-loop, so only your eyes can confirm that an axis really turned.
"""

from __future__ import annotations

import argparse
import base64
import queue
import re
import socket
import sys
import threading
import time
from dataclasses import dataclass, field
from pathlib import Path
from typing import Callable

REPO_ROOT = Path(__file__).resolve().parent.parent
DEFAULT_HOST = "pantilt-cam.local"
YAW, PITCH = 1, 2  # bits of the moving / powered masks

# Fallbacks if config.h cannot be read
CONFIG_DEFAULTS: dict[str, float | str] = {
    "FIRMWARE_VERSION": "",
    "YAW_MIN_DEG": -170.0,
    "YAW_MAX_DEG": 170.0,
    "PITCH_MIN_DEG": -60.0,
    "PITCH_MAX_DEG": 60.0,
    "JOY_TIMEOUT_MS": 500.0,
}

CHECKS = ["serial", "http", "capture", "stream", "ws", "cmd", "time", "photo",
          "jog_yaw", "jog_pitch", "joy_timeout", "goto", "limits", "park"]
MOTION_CHECKS = {"jog_yaw", "jog_pitch", "joy_timeout", "goto", "limits", "park"}
FILENAME_RE = re.compile(r'filename="?(IMG_\d{8}_\d{6}\.jpg)"?')

VERBOSE = False


def log(msg: str) -> None:
    if VERBOSE:
        print(f"      {msg}")


# ---------------------------------------------------------------------------
# Pure helpers (unit-tested in tests/test_board_test.py)
# ---------------------------------------------------------------------------

_DEFINE_STR_RE = re.compile(r'^\s*#\s*define\s+(\w+)\s+"((?:[^"\\]|\\.)*)"', re.M)
_DEFINE_NUM_RE = re.compile(r'^\s*#\s*define\s+(\w+)\s+\(?\s*(-?\d+(?:\.\d*)?)f?\s*\)?\s*(?://.*)?$', re.M)


def parse_secrets(text: str) -> dict[str, str]:
    """All `#define NAME "value"` string macros of a header (C escapes \\" and \\\\ resolved)."""
    out = {}
    for name, value in _DEFINE_STR_RE.findall(text):
        out[name] = re.sub(r'\\(.)', r'\1', value)
    return out


def parse_config(text: str) -> dict[str, float | str]:
    """Numeric and string `#define`s of config.h, on top of CONFIG_DEFAULTS."""
    cfg = dict(CONFIG_DEFAULTS)
    for name, value in _DEFINE_NUM_RE.findall(text):
        cfg[name] = float(value)
    cfg.update(parse_secrets(text))
    return cfg


def load_credentials(root: Path = REPO_ROOT) -> tuple[str, str, str]:
    """(user, password, source file name); empty strings if nothing is found."""
    for name in ("secrets.h", "secrets.h.example"):
        p = root / name
        if p.is_file():
            s = parse_secrets(p.read_text(encoding="utf-8", errors="replace"))
            if "AUTH_USERNAME" in s or "AUTH_PASSWORD" in s:
                return s.get("AUTH_USERNAME", ""), s.get("AUTH_PASSWORD", ""), name
    return "", "", "none"


@dataclass
class State:
    yaw: float
    pitch: float
    moving: int
    powered: int
    time: int

    def __str__(self) -> str:
        return (f"yaw={self.yaw:.1f} pitch={self.pitch:.1f} moving={self.moving} "
                f"powered={self.powered} time={self.time}")


def parse_state(line: str) -> State | None:
    """`STATE <yaw> <pitch> <moving> <powered> <unix_seconds>` -> State, else None."""
    parts = line.strip().split()
    if len(parts) != 6 or parts[0] != "STATE":
        return None
    try:
        return State(float(parts[1]), float(parts[2]), int(parts[3]), int(parts[4]), int(parts[5]))
    except ValueError:
        return None


EVENT_NAMES = {"HELLO", "STATE", "PHOTO", "LIMIT", "MOTORS", "SYS"}


def classify(line: str) -> str:
    """'reply' for OK/ERR lines, 'event' for HELLO/STATE/PHOTO/LIMIT, else 'other'."""
    head = line.strip().split(" ", 1)[0]
    if head in ("OK", "ERR"):
        return "reply"
    if head in EVENT_NAMES:
        return "event"
    return "other"


def is_jpeg(data: bytes) -> bool:
    """SOI at the start, EOI at the end (trailing zero padding from the camera DMA is allowed)."""
    return len(data) > 4 and data[:2] == b"\xff\xd8" and data.rstrip(b"\x00")[-2:] == b"\xff\xd9"


def jpeg_dimensions(data: bytes) -> tuple[int, int] | None:
    """(width, height) from the first SOFn marker, or None."""
    i = 2
    while i + 9 < len(data):
        if data[i] != 0xFF:
            return None
        marker = data[i + 1]
        if marker == 0xFF:  # fill byte
            i += 1
            continue
        if marker in (0xD8, 0x01) or 0xD0 <= marker <= 0xD7:
            i += 2
            continue
        seg_len = int.from_bytes(data[i + 2:i + 4], "big")
        if 0xC0 <= marker <= 0xCF and marker not in (0xC4, 0xC8, 0xCC):
            h = int.from_bytes(data[i + 5:i + 7], "big")
            w = int.from_bytes(data[i + 7:i + 9], "big")
            return w, h
        i += 2 + seg_len
    return None


def boundary_from_content_type(ctype: str) -> bytes | None:
    m = re.search(r'boundary="?([^";\s]+)"?', ctype or "", re.I)
    return m.group(1).encode() if m else None


def parse_mjpeg_frames(buf: bytes, boundary: bytes) -> tuple[list[bytes], bytes]:
    """Split complete parts out of a multipart/x-mixed-replace byte buffer.

    Returns (frame payloads, remaining bytes to prepend to the next chunk). Uses the part's
    Content-Length when present, otherwise the next boundary. A boundary given with leading
    dashes (some servers do that) works too. Junk before the first boundary is dropped.
    """
    delim = b"--" + boundary.lstrip(b"-")
    frames: list[bytes] = []
    pos = 0
    while True:
        start = buf.find(delim, pos)
        if start < 0:
            # keep a tail that could be the beginning of a split delimiter
            return frames, buf[max(pos, len(buf) - len(delim) - 4):]
        hdr_end = buf.find(b"\r\n\r\n", start)
        if hdr_end < 0:
            return frames, buf[start:]
        headers = {}
        for raw in buf[start + len(delim):hdr_end].split(b"\r\n"):
            if b":" in raw:
                k, v = raw.split(b":", 1)
                headers[k.strip().lower()] = v.strip()
        body_start = hdr_end + 4
        clen = headers.get(b"content-length")
        if clen is not None and clen.isdigit():
            body_end = body_start + int(clen)
            if len(buf) < body_end:
                return frames, buf[start:]
            frames.append(buf[body_start:body_end])
            pos = body_end
        else:
            nxt = buf.find(delim, body_start)
            if nxt < 0:
                return frames, buf[start:]
            body = buf[body_start:nxt]
            if body.endswith(b"\r\n"):
                body = body[:-2]
            frames.append(body)
            pos = nxt


def find_boot_info(lines: list[str]) -> dict:
    """Version, IP, error lines and panics from a boot log."""
    info: dict = {"version": None, "ip": None, "errors": [], "panic": [], "ready": False}
    for ln in lines:
        if info["version"] is None:
            m = re.search(r"firmware\s+(\S+)", ln, re.I)
            if m:
                info["version"] = m.group(1)
        if "Camera Ready" in ln:
            info["ready"] = True
        if info["ip"] is None or "Camera Ready" in ln:
            if "IP" in ln or "http://" in ln:
                m = re.search(r"\b(\d{1,3}(?:\.\d{1,3}){3})\b", ln)
                if m and m.group(1) != "0.0.0.0":
                    info["ip"] = m.group(1)
        # ESP-IDF "E (1234) tag: ..." and Arduino "[  1234][E][file.cpp:12] ..."
        if re.match(r"\s*E \(\d+\)", ln) or re.match(r"\s*\[\s*\d+\]\[E\]", ln):
            info["errors"].append(ln.strip())
        if "Guru Meditation" in ln or "Backtrace" in ln or "abort()" in ln:
            info["panic"].append(ln.strip())
    return info


# ---------------------------------------------------------------------------
# WebSocket client
# ---------------------------------------------------------------------------

class CheckFailed(Exception):
    pass


class CheckSkipped(Exception):
    pass


class BoardWS:
    """WebSocket connection with a reader thread.

    Replies (OK/ERR) and events (HELLO/STATE/PHOTO/LIMIT) land in two separate append-only
    queues. Waiters pass the queue length from before they sent something, so old lines are
    never mistaken for new ones and no line is lost to another waiter.
    """

    def __init__(self, url: str, user: str, password: str, timeout: float = 5.0):
        import websocket  # websocket-client

        headers = []
        if user or password:
            token = base64.b64encode(f"{user}:{password}".encode()).decode()
            headers.append(f"Authorization: Basic {token}")
        self.ws = websocket.create_connection(url, header=headers, timeout=timeout)
        self.connected_at = time.monotonic()
        self.ws.settimeout(0.3)
        self.replies: list[tuple[float, str]] = []
        self.events: list[tuple[float, str]] = []
        self.cv = threading.Condition()
        self.closed: str | None = None
        self._stop = False
        self._thread = threading.Thread(target=self._reader, daemon=True)
        self._thread.start()

    def _reader(self) -> None:
        import websocket

        while not self._stop:
            try:
                msg = self.ws.recv()
            except websocket.WebSocketTimeoutException:
                continue
            except Exception as e:  # closed / reset
                with self.cv:
                    self.closed = f"{type(e).__name__}: {e}" if str(e) else type(e).__name__
                    self.cv.notify_all()
                return
            if isinstance(msg, bytes):
                msg = msg.decode("utf-8", "replace")
            now = time.monotonic()
            for line in msg.replace("\r", "").split("\n"):
                if not line.strip():
                    continue
                kind = classify(line)
                if kind != "event" or not line.startswith("STATE") or VERBOSE:
                    log(f"<- {line}")
                with self.cv:
                    (self.replies if kind == "reply" else self.events).append((now, line.strip()))
                    self.cv.notify_all()

    def close(self) -> None:
        self._stop = True
        try:
            self.ws.close(timeout=1)
        except Exception:
            pass
        self._thread.join(timeout=2)

    def send(self, line: str) -> None:
        if self.closed:
            raise CheckFailed(f"WebSocket closed ({self.closed})")
        log(f"-> {line}")
        self.ws.send(line)

    def _wait(self, lst: list, start: int, pred: Callable[[str], bool], timeout: float) -> tuple[int, str] | None:
        deadline = time.monotonic() + timeout
        i = start
        with self.cv:
            while True:
                while i < len(lst):
                    if pred(lst[i][1]):
                        return i, lst[i][1]
                    i += 1
                remaining = deadline - time.monotonic()
                if remaining <= 0 or self.closed:
                    return None
                self.cv.wait(remaining)

    def mark(self) -> tuple[int, int]:
        with self.cv:
            return len(self.replies), len(self.events)

    def command(self, line: str, timeout: float = 2.0) -> list[str]:
        """Send a command, return the tokens after `OK <CMD>`. ERR / timeout -> CheckFailed."""
        name = line.split()[0].upper()
        r0, _ = self.mark()
        self.send(line)
        hit = self._wait(self.replies, r0, lambda s: s.split()[1:2] == [name], timeout)
        if hit is None:
            raise CheckFailed(f"no reply to {line!r} within {timeout:.0f} s"
                              + (f" (connection closed: {self.closed})" if self.closed else ""))
        tokens = hit[1].split()
        if tokens[0] != "OK":
            raise CheckFailed(f"{line!r} -> {hit[1]!r}")
        return tokens[2:]

    def wait_event(self, pred: Callable[[str], bool], timeout: float, since: int = 0) -> str | None:
        hit = self._wait(self.events, since, pred, timeout)
        return hit[1] if hit else None

    def fresh_state(self, timeout: float = 2.0) -> State:
        """STATUS -> the next STATE line."""
        _, e0 = self.mark()
        self.command("STATUS", timeout)
        line = self.wait_event(lambda s: parse_state(s) is not None, timeout, e0)
        if line is None:
            raise CheckFailed("OK STATUS but no STATE line followed")
        return parse_state(line)  # type: ignore[return-value]

    def wait_stopped(self, mask: int, timeout: float) -> tuple[State, float]:
        """Poll STATUS every 200 ms until the axes in `mask` are not moving. Returns (state, seconds)."""
        t0 = time.monotonic()
        while True:
            st = self.fresh_state()
            if not st.moving & mask:
                return st, time.monotonic() - t0
            if time.monotonic() - t0 > timeout:
                raise CheckFailed(f"still moving after {timeout:.1f} s ({st})")
            time.sleep(0.2)


# ---------------------------------------------------------------------------
# Test context and checks
# ---------------------------------------------------------------------------

@dataclass
class Ctx:
    host: str
    user: str
    password: str
    cfg: dict
    serial_port: str | None = None
    ws: BoardWS | None = None
    ws_error: str | None = None
    http_down: str | None = None
    hello: str | None = None
    serial_ip: str | None = None
    moved: bool = False
    _session: object = None
    notes: list[str] = field(default_factory=list)

    @property
    def base(self) -> str:
        return f"http://{self.host}"

    def http(self):
        import requests

        if self._session is None:
            s = requests.Session()
            if self.user or self.password:
                s.auth = (self.user, self.password)
            self._session = s
        return self._session

    def get(self, path: str, port: int | None = None, **kw):
        if self.http_down:
            raise CheckSkipped(self.http_down)
        host = f"{self.host.rsplit(':', 1)[0]}:{port}" if port else self.host
        url = f"http://{host}{path}"
        kw.setdefault("timeout", (4, 6))
        log(f"GET {url} {kw.get('params') or ''}")
        r = self.http().get(url, **kw)
        log(f"=> {r.status_code} {r.headers.get('Content-Type', '')}")
        if r.status_code == 401:
            raise CheckFailed("401 Unauthorized: wrong credentials (check AUTH_USERNAME/AUTH_PASSWORD "
                              "in secrets.h or pass --user/--password)")
        return r

    def get_ws(self) -> BoardWS:
        if self.ws is not None and not self.ws.closed:
            return self.ws
        if self.http_down:
            raise CheckSkipped(self.http_down)
        if self.ws_error:
            raise CheckFailed(f"WebSocket unavailable: {self.ws_error}")
        import websocket

        try:
            self.ws = BoardWS(f"ws://{self.host}/ws", self.user, self.password)
        except websocket.WebSocketBadStatusException as e:
            code = getattr(e, "status_code", "?")
            self.ws_error = f"handshake rejected with HTTP {code}"
            if code == 401:
                self.ws_error += " (wrong credentials)"
            elif code == 404:
                self.ws_error += " (/ws not implemented by this firmware?)"
            raise CheckFailed(self.ws_error) from None
        except Exception as e:
            self.ws_error = f"{type(e).__name__}: {e}"
            raise CheckFailed(self.ws_error) from None
        return self.ws


def check_jpeg_response(r, what: str) -> tuple[bytes, str, str]:
    """Common checks for /capture and /photo. Returns (data, filename, detail)."""
    if r.status_code != 200:
        raise CheckFailed(f"{what}: HTTP {r.status_code}")
    data = r.content
    if not is_jpeg(data):
        raise CheckFailed(f"{what}: not a JPEG ({len(data)} bytes, starts {data[:4].hex()}, ends {data[-4:].hex()})")
    dims = jpeg_dimensions(data)
    ctype = r.headers.get("Content-Type", "")
    cdisp = r.headers.get("Content-Disposition", "")
    m = FILENAME_RE.search(cdisp)
    detail = f"{len(data) / 1024:.0f} KiB" + (f", {dims[0]}x{dims[1]}" if dims else "")
    if not ctype.startswith("image/jpeg"):
        raise CheckFailed(f"{detail}, Content-Type {ctype!r}, expected image/jpeg")
    if not m:
        raise CheckFailed(f"{detail}, Content-Disposition {cdisp!r} has no IMG_YYYYMMDD_HHMMSS.jpg filename")
    return data, m.group(1), f"{detail}, {m.group(1)}"


def chk_http(ctx: Ctx) -> str:
    import requests

    log(f"GET {ctx.base}/status")
    try:
        r = ctx.http().get(f"{ctx.base}/status", timeout=(4, 6))
    except requests.RequestException as e:
        ctx.http_down = f"board not reachable over HTTP ({type(e).__name__})"
        raise CheckFailed(f"{ctx.base}/status: {type(e).__name__}: {e}") from None
    log(f"=> {r.status_code} {r.text[:200]!r}")
    if r.status_code == 401:
        ctx.http_down = "HTTP 401, credentials wrong"
        raise CheckFailed("401 Unauthorized: credentials are wrong (AUTH_USERNAME/AUTH_PASSWORD "
                          "in secrets.h, or pass --user/--password)")
    if r.status_code != 200:
        raise CheckFailed(f"HTTP {r.status_code}")
    try:
        js = r.json()
        return f"200, JSON with {len(js)} keys"
    except ValueError:
        return f"200, {len(r.content)} bytes (not JSON)"


def chk_capture(ctx: Ctx) -> str:
    r = ctx.get("/capture")
    return check_jpeg_response(r, "/capture")[2]


def chk_stream(ctx: Ctx, duration: float = 3.0) -> str:
    max_buf = 4 * 1024 * 1024
    r = ctx.get("/stream", port=81, stream=True, timeout=(4, 3))
    try:
        if r.status_code != 200:
            raise CheckFailed(f"HTTP {r.status_code}")
        boundary = boundary_from_content_type(r.headers.get("Content-Type", ""))
        buf = b""
        frames = bad = total = 0
        first_t = last_t = None
        t0 = time.monotonic()
        for chunk in r.iter_content(chunk_size=16384):
            buf += chunk
            if boundary is None:  # no boundary in the header: take it from the first "--xyz" line
                m = re.search(rb"--([^\r\n]+)\r\n", buf)
                if not m:
                    if len(buf) > 65536:
                        raise CheckFailed("no multipart boundary found")
                    continue
                boundary = m.group(1)
            got, buf = parse_mjpeg_frames(buf, boundary)
            now = time.monotonic()
            for f in got:
                if is_jpeg(f):
                    frames += 1
                    total += len(f)
                    first_t = first_t or now
                    last_t = now
                else:
                    bad += 1
            if len(buf) > max_buf:
                raise CheckFailed(f"{len(buf)} bytes without a complete part, boundary {boundary!r} wrong?")
            if now - t0 >= duration:
                break
    finally:
        r.close()
    if frames == 0:
        raise CheckFailed(f"no complete JPEG frame in {duration:.0f} s" + (f" ({bad} broken parts)" if bad else ""))
    span = (last_t - first_t) if frames > 1 else 0
    fps = (frames - 1) / span if span > 0 else 0.0
    detail = f"{frames} frames, {fps:.1f} fps, avg {total / frames / 1024:.0f} KiB"
    if bad:
        raise CheckFailed(f"{detail}, {bad} parts were not valid JPEGs")
    return detail


def chk_ws(ctx: Ctx) -> str:
    fresh = ctx.ws is None
    ws = ctx.get_ws()
    hello = ws.wait_event(lambda s: s.startswith("HELLO"), max(0.1, ws.connected_at + 2.0 - time.monotonic()))
    if hello is None:
        raise CheckFailed("no HELLO within 2 s after connect" if fresh else "no HELLO received")
    ver = hello.split(" ", 1)[1] if " " in hello else ""
    ctx.hello = ver
    if ws.command("PING") != []:
        raise CheckFailed("PING reply has extra tokens")
    v = " ".join(ws.command("VERSION"))
    if v != ver:
        raise CheckFailed(f"VERSION {v!r} differs from HELLO {ver!r}")
    st = ws.fresh_state()
    detail = f"HELLO {ver}; {st}"
    exp = ctx.cfg.get("FIRMWARE_VERSION")
    if exp and exp != ver:
        detail += f" (config.h has {exp})"
    return detail


def chk_cmd(ctx: Ctx) -> str:
    r = ctx.get("/cmd", params={"c": "PING"})
    body = r.text.strip()
    if r.status_code != 200 or body != "OK PING":
        raise CheckFailed(f"HTTP {r.status_code}, body {body[:60]!r}, expected 'OK PING'")
    return "OK PING"


def chk_time(ctx: Ctx) -> str:
    ws = ctx.get_ws()
    st = ws.fresh_state()
    note = "clock already set"
    if st.time == 0:
        ws.command(f"TIME {int(time.time())}")
        st = ws.fresh_state()
        note = "set via TIME"
    off = st.time - time.time()
    if abs(off) > 5:
        raise CheckFailed(f"{note}, board clock off by {off:+.0f} s (STATE time {st.time})")
    return f"{note}, offset {off:+.1f} s"


def chk_photo(ctx: Ctx) -> str:
    ws = ctx.get_ws()
    _, e0 = ws.mark()
    toks = ws.command("PHOTO", timeout=5)
    if len(toks) != 1:
        raise CheckFailed(f"OK PHOTO reply has tokens {toks}, expected one id")
    pid = toks[0]
    ev = ws.wait_event(lambda s: s.split()[:2] == ["PHOTO", pid], 3.0, e0)
    if ev is None:
        raise CheckFailed(f"OK PHOTO {pid} but no 'PHOTO {pid} <ts>' event within 3 s")
    parts = ev.split()
    if len(parts) != 3 or not re.fullmatch(r"\d{8}_\d{6}", parts[2]):
        raise CheckFailed(f"malformed event {ev!r}")
    ts = parts[2]
    r = ctx.get("/photo", params={"id": pid})
    _, fname, detail = check_jpeg_response(r, f"/photo?id={pid}")
    if fname != f"IMG_{ts}.jpg":
        raise CheckFailed(f"{detail}, but the event says {ts}")
    return f"id {pid}, {detail}"


def _jog(ctx: Ctx, axis: int) -> str:
    ws = ctx.get_ws()
    ctx.moved = True
    name = "yaw" if axis == YAW else "pitch"
    ws.command("HOME")
    ws.wait_stopped(YAW | PITCH, 30)
    before = ws.fresh_state()
    _, e0 = ws.mark()
    cmd = "JOY 0.5 0" if axis == YAW else "JOY 0 0.5"
    seen_moving = False
    t_end = time.monotonic() + 1.5
    try:
        while time.monotonic() < t_end:
            ws.send(cmd)
            time.sleep(0.1)
    finally:
        ws.send("JOY 0 0")
    for _, line in ws.events[e0:]:
        s = parse_state(line)
        if s and s.moving & axis:
            seen_moving = True
    after, t_stop = ws.wait_stopped(axis, 2.0)
    d_main = (after.yaw - before.yaw) if axis == YAW else (after.pitch - before.pitch)
    d_other = (after.pitch - before.pitch) if axis == YAW else (after.yaw - before.yaw)
    limit = ws.wait_event(lambda s: s.startswith("LIMIT"), 0, e0)
    detail = (f"{name} {d_main:+.1f} deg, other axis {d_other:+.1f}, stopped {t_stop:.1f} s after JOY 0 0"
              + ("" if seen_moving else ", moving bit never seen") + (f", {limit}" if limit else ""))
    if d_main < 1.0:
        raise CheckFailed(f"{detail}: expected a clear positive move")
    if abs(d_other) > 0.5:
        raise CheckFailed(f"{detail}: the other axis moved")
    return detail


def chk_jog_yaw(ctx: Ctx) -> str:
    return _jog(ctx, YAW)


def chk_jog_pitch(ctx: Ctx) -> str:
    return _jog(ctx, PITCH)


def chk_joy_timeout(ctx: Ctx) -> str:
    ws = ctx.get_ws()
    ctx.moved = True
    ws.command("HOME")
    ws.wait_stopped(YAW | PITCH, 30)
    before = ws.fresh_state()
    budget = float(ctx.cfg["JOY_TIMEOUT_MS"]) / 1000 + 1.5
    t0 = time.monotonic()
    ws.send("JOY 0.5 0")
    try:
        after, _ = ws.wait_stopped(YAW, budget)
    except CheckFailed:
        ws.send("JOY 0 0")
        ws.command("STOP")
        raise CheckFailed(f"yaw still moving {budget:.1f} s after a single JOY (no timeout?)") from None
    dt = time.monotonic() - t0
    moved = after.yaw - before.yaw
    if abs(moved) < 0.3:
        raise CheckFailed(f"yaw moved only {moved:+.1f} deg: the single JOY did not start a move")
    return f"stopped by itself after {dt:.1f} s (budget {budget:.1f} s), moved {moved:+.1f} deg"


def chk_goto(ctx: Ctx) -> str:
    ws = ctx.get_ws()
    ctx.moved = True
    toks = ws.command("GOTO 10 5")
    if len(toks) != 2 or abs(float(toks[0]) - 10) > 0.05 or abs(float(toks[1]) - 5) > 0.05:
        raise CheckFailed(f"OK GOTO {' '.join(toks)}, expected 10 5")
    st, t1 = ws.wait_stopped(YAW | PITCH, 15)
    if abs(st.yaw - 10) > 0.5 or abs(st.pitch - 5) > 0.5:
        raise CheckFailed(f"GOTO 10 5 ended at yaw={st.yaw:.1f} pitch={st.pitch:.1f}")
    ws.command("HOME")
    st2, t2 = ws.wait_stopped(YAW | PITCH, 15)
    if abs(st2.yaw) > 0.5 or abs(st2.pitch) > 0.5:
        raise CheckFailed(f"HOME ended at yaw={st2.yaw:.1f} pitch={st2.pitch:.1f}")
    return f"GOTO 10 5 -> {st.yaw:.1f}/{st.pitch:.1f} in {t1:.1f} s, HOME -> {st2.yaw:.1f}/{st2.pitch:.1f} in {t2:.1f} s"


def chk_limits(ctx: Ctx) -> str:
    ws = ctx.get_ws()
    ctx.moved = True
    c = ctx.cfg
    out = []
    try:
        for req, exp in (("GOTO 999 999", (c["YAW_MAX_DEG"], c["PITCH_MAX_DEG"])),
                         ("GOTO -999 -999", (c["YAW_MIN_DEG"], c["PITCH_MIN_DEG"]))):
            toks = ws.command(req)
            ws.command("STOP")
            got = tuple(float(t) for t in toks)
            if len(got) != 2 or any(abs(g - float(e)) > 0.05 for g, e in zip(got, exp)):
                raise CheckFailed(f"{req} -> OK GOTO {' '.join(toks)}, expected {exp[0]:g} {exp[1]:g}")
            out.append(f"{req.split()[1]} -> {got[0]:g}/{got[1]:g}")
    finally:
        try:
            ws.command("STOP")
            ws.command("HOME")
        except CheckFailed:
            pass
    return ", ".join(out)


def chk_park(ctx: Ctx) -> str:
    ws = ctx.get_ws()
    ws.send("JOY 0 0")
    ws.command("HOME")
    st, dt = ws.wait_stopped(YAW | PITCH, 30)
    ws.command("RELEASE")
    time.sleep(float(ctx.cfg.get("STEPPER_RELEASE_DELAY_MS", 300)) / 1000 + 0.2)
    st2 = ws.fresh_state()
    detail = f"home at {st.yaw:.1f}/{st.pitch:.1f} after {dt:.1f} s, powered={st2.powered}"
    if abs(st.yaw) > 0.5 or abs(st.pitch) > 0.5:
        raise CheckFailed(f"{detail}: not at 0/0")
    if st2.powered:
        raise CheckFailed(f"{detail}: coils still powered after RELEASE")
    return detail


def chk_serial(ctx: Ctx, wait_s: float = 30.0) -> str:
    import serial  # pyserial

    port = ctx.serial_port
    s = serial.Serial()
    s.port, s.baudrate, s.timeout = port, 115200, 0.2
    s.dtr = False  # GPIO0 high = normal boot
    s.rts = False
    s.open()
    lines: list[str] = []
    try:
        s.reset_input_buffer()
        s.rts = True  # EN low = reset
        time.sleep(0.15)
        s.rts = False
        partial = b""
        t0 = time.monotonic()
        ready = False
        while time.monotonic() - t0 < wait_s and not ready:
            try:
                data = s.read(4096)
            except serial.SerialException as e:  # native USB re-enumerates on reset
                log(f"serial: {e}; reopening")
                s.close()
                time.sleep(0.5)
                try:
                    s.open()
                except serial.SerialException:
                    pass
                continue
            if not data:
                continue
            partial += data
            *done, partial = partial.split(b"\n")
            for raw in done:
                ln = raw.decode("utf-8", "replace").rstrip("\r")
                lines.append(ln)
                log(f"serial| {ln}")
                if "Camera Ready" in ln:
                    ready = True
        if partial:
            lines.append(partial.decode("utf-8", "replace"))
    finally:
        s.close()
    info = find_boot_info(lines)
    for ln in info["errors"] + info["panic"]:
        print(f"      ! {ln}")
    if info["ip"]:
        ctx.notes.append(f"serial: board IP {info['ip']}")
    ctx.serial_ip = info["ip"]
    detail = (f"firmware {info['version'] or '?'}, IP {info['ip'] or '?'}, "
              f"{len(info['errors'])} 'E (' lines, {len(lines)} log lines")
    if info["panic"]:
        raise CheckFailed(f"{detail}, crash: {info['panic'][0]}")
    if not info["ready"]:
        raise CheckFailed(f"{detail}, no 'Camera Ready' within {wait_s:.0f} s")
    return detail


CHECK_FUNCS: dict[str, Callable[[Ctx], str]] = {
    "serial": chk_serial, "http": chk_http, "capture": chk_capture, "stream": chk_stream,
    "ws": chk_ws, "cmd": chk_cmd, "time": chk_time, "photo": chk_photo,
    "jog_yaw": chk_jog_yaw, "jog_pitch": chk_jog_pitch, "joy_timeout": chk_joy_timeout,
    "goto": chk_goto, "limits": chk_limits, "park": chk_park,
}


# ---------------------------------------------------------------------------
# Runner
# ---------------------------------------------------------------------------

def resolve(host: str, timeout: float = 5.0) -> str | None:
    """IPv4 address for host (getaddrinfo has no timeout, so run it in a thread)."""
    q: queue.Queue = queue.Queue()

    def work():
        try:
            q.put(socket.getaddrinfo(host, 80, socket.AF_INET, socket.SOCK_STREAM)[0][4][0])
        except OSError:
            q.put(None)

    threading.Thread(target=work, daemon=True).start()
    try:
        return q.get(timeout=timeout)
    except queue.Empty:
        return None


def main(argv: list[str] | None = None) -> int:
    global VERBOSE
    if hasattr(sys.stdout, "reconfigure"):
        sys.stdout.reconfigure(encoding="utf-8", errors="replace")

    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--host", default=None, help=f"board host name or IP[:port] (default {DEFAULT_HOST})")
    ap.add_argument("--user", default=None, help="login user (default: AUTH_USERNAME from secrets.h)")
    ap.add_argument("--password", default=None, help="login password (default: AUTH_PASSWORD from secrets.h)")
    ap.add_argument("--serial", default=None, metavar="PORT", help="serial port, e.g. COM4: reset + boot log check")
    ap.add_argument("--no-move", action="store_true", help="skip all checks that move the motors")
    ap.add_argument("--only", default=None, metavar="NAME[,NAME]", help="run only these checks: " + ", ".join(CHECKS))
    ap.add_argument("-v", "--verbose", action="store_true", help="print every request and protocol line")
    args = ap.parse_args(argv)
    VERBOSE = args.verbose

    selected = list(CHECKS)
    if args.only:
        wanted = [n.strip() for n in args.only.split(",") if n.strip()]
        unknown = [n for n in wanted if n not in CHECKS]
        if unknown:
            ap.error(f"unknown check(s) {', '.join(unknown)}; choose from {', '.join(CHECKS)}")
        selected = [n for n in CHECKS if n in wanted]
    if not args.serial and "serial" in selected:
        selected.remove("serial")

    user, password, src = load_credentials()
    if args.user is not None:
        user, src = args.user, "--user"
    if args.password is not None:
        password = args.password
    cfg_path = REPO_ROOT / "config.h"
    cfg = parse_config(cfg_path.read_text(encoding="utf-8", errors="replace")) if cfg_path.is_file() else dict(CONFIG_DEFAULTS)

    ctx = Ctx(host=args.host or DEFAULT_HOST, user=user, password=password, cfg=cfg, serial_port=args.serial)
    results: list[tuple[str, str, str, float]] = []

    def run(name: str, fn: Callable[[Ctx], str] | None = None, skip: str | None = None,
            fail: str | None = None) -> None:
        t0 = time.monotonic()
        if skip is not None:
            status, detail = "SKIP", skip
        elif fail is not None:
            status, detail = "FAIL", fail
        else:
            try:
                status, detail = "PASS", fn(ctx)  # type: ignore[misc]
            except CheckSkipped as e:
                status, detail = "SKIP", str(e)
            except CheckFailed as e:
                status, detail = "FAIL", str(e)
            except Exception as e:
                status, detail = "FAIL", f"{type(e).__name__}: {e}"
        dt = time.monotonic() - t0
        results.append((name, status, detail, dt))
        print(f"  [{status}] {name:<12} {detail}  ({dt:.1f} s)", flush=True)

    print(f"Board test, credentials: user {user!r} from {src}"
          + ("" if args.password is None else ", password from --password"))

    if "serial" in selected:
        print(f"Serial boot log on {args.serial} (resetting the board) ...")
        run("serial", chk_serial)
        selected.remove("serial")
        ip = ctx.serial_ip
        if ip and not args.host:
            ctx.host = ip
            print(f"Using host {ip} from the boot log")

    if selected:
        name, sep, port = ctx.host.partition(":")  # optional host:port for the HTTP/WS server
        ip = resolve(name)
        if ip is None:
            msg = f"cannot resolve {name}"
            if name.endswith(".local"):
                msg += (" (mDNS often does not work on Windows: pass --host <ip>, "
                        "the IP is in the serial log, or use --serial COMx)")
            run("resolve", fail=msg)
            for n in selected:
                run(n, skip="host not resolved")
            selected = []
        else:
            if ip != name:
                print(f"{name} -> {ip}")
            ctx.host = ip + sep + port
            print(f"Testing http://{ctx.host}\n")

    for n in selected:
        if n in MOTION_CHECKS and args.no_move:
            run(n, skip="--no-move")
        else:
            if n in MOTION_CHECKS and n != "park":
                print(f"  ... {n}: watch the camera, it moves now")
            run(n, CHECK_FUNCS[n])

    # Motion checks always end parked, even with --only or after a failure
    if ctx.moved and "park" not in selected and not args.no_move:
        run("park", chk_park)

    if ctx.ws is not None:
        if ctx.moved and not ctx.ws.closed:
            try:  # best effort: never leave the axes jogging
                ctx.ws.send("JOY 0 0")
            except Exception:
                pass
        ctx.ws.close()

    width = max(len(r[0]) for r in results) if results else 4
    print("\nSummary")
    print(f"  {'check':<{width}}  result  time    detail")
    for name, status, detail, dt in results:
        print(f"  {name:<{width}}  {status:<6}  {dt:5.1f}s  {detail}")
    counts = {s: sum(1 for r in results if r[1] == s) for s in ("PASS", "FAIL", "SKIP")}
    print(f"\n{counts['PASS']} passed, {counts['FAIL']} failed, {counts['SKIP']} skipped")
    for n in ctx.notes:
        print(f"  note: {n}")
    return 1 if counts["FAIL"] else 0


if __name__ == "__main__":
    sys.exit(main())
