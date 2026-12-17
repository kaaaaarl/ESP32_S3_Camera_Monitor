"""Offline tests for the pure helpers of tools/board_test.py (no board needed)."""

import importlib.util
import sys
from pathlib import Path

import pytest

_PATH = Path(__file__).resolve().parent.parent / "tools" / "board_test.py"
_spec = importlib.util.spec_from_file_location("board_test", _PATH)
bt = importlib.util.module_from_spec(_spec)
sys.modules["board_test"] = bt  # dataclasses need the module registered
_spec.loader.exec_module(bt)


# --- parse_state -------------------------------------------------------------

def test_parse_state_ok():
    s = bt.parse_state("STATE 3.2 -0.5 1 3 1797512345")
    assert s == bt.State(3.2, -0.5, 1, 3, 1797512345)


def test_parse_state_trailing_whitespace():
    assert bt.parse_state("STATE 0.0 0.0 0 0 0\r\n") == bt.State(0.0, 0.0, 0, 0, 0)


@pytest.mark.parametrize("line", [
    "STATE 1 2 3 4",            # too few fields
    "STATE 1 2 3 4 5 6",        # too many
    "STATE a 2 3 4 5",          # not a number
    "STATE 1 2 1.5 0 0",        # mask must be an int
    "OK STATE 1 2 0 0 0",
    "HELLO 0.2.0",
    "",
])
def test_parse_state_rejects(line):
    assert bt.parse_state(line) is None


# --- parse_secrets / config -----------------------------------------------------

SECRETS = r'''
// comment "with quotes"
#define WIFI_SSID        "my wifi"
#define AUTH_USERNAME    "admin"
#define AUTH_PASSWORD    "p\"w\\d"   // trailing comment
  #  define SPACED "x"
#define NUMBER 5
//#define COMMENTED "no"
'''


def test_parse_secrets():
    s = bt.parse_secrets(SECRETS)
    assert s["AUTH_USERNAME"] == "admin"
    assert s["AUTH_PASSWORD"] == 'p"w\\d'
    assert s["WIFI_SSID"] == "my wifi"
    assert s["SPACED"] == "x"
    assert "NUMBER" not in s
    assert "COMMENTED" not in s


def test_load_credentials_prefers_secrets_h(tmp_path):
    (tmp_path / "secrets.h.example").write_text('#define AUTH_USERNAME "ex"\n#define AUTH_PASSWORD "ex"\n')
    assert bt.load_credentials(tmp_path) == ("ex", "ex", "secrets.h.example")
    (tmp_path / "secrets.h").write_text('#define AUTH_USERNAME "real"\n#define AUTH_PASSWORD "pw"\n')
    assert bt.load_credentials(tmp_path) == ("real", "pw", "secrets.h")


def test_load_credentials_none(tmp_path):
    assert bt.load_credentials(tmp_path) == ("", "", "none")


def test_parse_config_real_file():
    cfg = bt.parse_config((_PATH.parent.parent / "config.h").read_text(encoding="utf-8"))
    assert cfg["YAW_MAX_DEG"] == 170.0
    assert cfg["PITCH_MIN_DEG"] == -60.0
    assert cfg["JOY_TIMEOUT_MS"] == 500.0
    assert cfg["FIRMWARE_VERSION"]
    assert cfg["MDNS_HOSTNAME"] == "pantilt-cam"


# --- classify ------------------------------------------------------------------

@pytest.mark.parametrize("line,kind", [
    ("OK PING", "reply"),
    ("OK PHOTO 12", "reply"),
    ("ERR GOTO bad args", "reply"),
    ("HELLO 0.2.0-stepper", "event"),
    ("STATE 1.0 2.0 0 0 0", "event"),
    ("PHOTO 12 20261217_142233", "event"),
    ("LIMIT yaw max", "event"),
    ("OKAY", "other"),
    ("garbage", "other"),
    ("", "other"),
])
def test_classify(line, kind):
    assert bt.classify(line) == kind


# --- JPEG helpers ----------------------------------------------------------------

def fake_jpeg(w=1024, h=768, payload=b"\x11\x22\x33"):
    app0 = b"\xff\xe0" + (16).to_bytes(2, "big") + b"JFIF\x00" + b"\x00" * 9
    sof0 = b"\xff\xc0" + (17).to_bytes(2, "big") + b"\x08" + h.to_bytes(2, "big") + w.to_bytes(2, "big") + b"\x03" + b"\x00" * 9
    return b"\xff\xd8" + app0 + sof0 + payload + b"\xff\xd9"


def test_is_jpeg():
    assert bt.is_jpeg(fake_jpeg())
    assert bt.is_jpeg(fake_jpeg() + b"\x00\x00")    # DMA padding
    assert not bt.is_jpeg(b"\xff\xd8\x00\x00")
    assert not bt.is_jpeg(b"<html>401</html>")


def test_jpeg_dimensions():
    assert bt.jpeg_dimensions(fake_jpeg(800, 600)) == (800, 600)
    assert bt.jpeg_dimensions(b"\xff\xd8garbage-garbage") is None


def test_filename_re():
    assert bt.FILENAME_RE.search('attachment; filename="IMG_20261217_142233.jpg"').group(1) == "IMG_20261217_142233.jpg"
    assert bt.FILENAME_RE.search("inline; filename=IMG_00000000_000000.jpg")
    assert not bt.FILENAME_RE.search("inline; filename=capture.jpg")


# --- MJPEG splitter ----------------------------------------------------------------

BOUNDARY = b"123456789000000000000987654321"


def part(jpg, with_length=True, boundary=BOUNDARY):
    hdr = b"Content-Type: image/jpeg\r\n"
    if with_length:
        hdr += b"Content-Length: %d\r\nX-Timestamp: 1.000000\r\n" % len(jpg)
    return b"\r\n--" + boundary + b"\r\n" + hdr + b"\r\n" + jpg


def test_boundary_from_content_type():
    assert bt.boundary_from_content_type("multipart/x-mixed-replace;boundary=" + BOUNDARY.decode()) == BOUNDARY
    assert bt.boundary_from_content_type('multipart/x-mixed-replace; boundary="abc"') == b"abc"
    assert bt.boundary_from_content_type("image/jpeg") is None


def test_mjpeg_whole_buffer():
    frames = [fake_jpeg(payload=bytes([i]) * 50) for i in range(3)]
    data = b"".join(part(f) for f in frames)
    got, rest = bt.parse_mjpeg_frames(data, BOUNDARY)
    assert got == frames
    assert len(rest) < 50


@pytest.mark.parametrize("chunk", [1, 7, 64, 1000])
def test_mjpeg_chunked_stream(chunk):
    frames = [fake_jpeg(payload=bytes([i]) * 300) for i in range(5)]
    # JPEG data that contains the boundary text must not split the frame (Content-Length wins)
    frames[2] = fake_jpeg(payload=b"--" + BOUNDARY + b"\r\n\r\n")
    data = b"junk before the first part" + b"".join(part(f) for f in frames)
    buf, got = b"", []
    for i in range(0, len(data), chunk):
        buf += data[i:i + chunk]
        out, buf = bt.parse_mjpeg_frames(buf, BOUNDARY)
        got += out
    assert got == frames


def test_mjpeg_without_content_length():
    frames = [fake_jpeg(payload=bytes([i]) * 20) for i in range(3)]
    data = b"".join(part(f, with_length=False) for f in frames) + b"\r\n--" + BOUNDARY + b"--\r\n"
    got, _ = bt.parse_mjpeg_frames(data, BOUNDARY)
    assert got == frames


def test_mjpeg_incomplete_part_is_kept():
    f = fake_jpeg()
    data = part(f)
    got, rest = bt.parse_mjpeg_frames(data[:-5], BOUNDARY)
    assert got == [] and rest == data[2:-5]  # leading CRLF before the delimiter is dropped
    got, rest = bt.parse_mjpeg_frames(rest + data[-5:], BOUNDARY)
    assert got == [f]


def test_mjpeg_boundary_given_with_dashes():
    f = fake_jpeg()
    got, _ = bt.parse_mjpeg_frames(part(f), b"--" + BOUNDARY)
    assert got == [f]


# --- boot log ------------------------------------------------------------------

def test_find_boot_info():
    log = [
        "ESP-ROM:esp32s3-20210327",
        "ESP32-S3 pan/tilt camera, firmware 0.2.0-stepper",
        "Steppers initialized / 步进电机初始化完成",
        "[WiFi] Connecting to 'home'.....",
        "[WiFi] Connected, IP 192.168.178.106",
        "E (1234) camera: Detected camera not supported.",
        "[  2345][E][sd.cpp:12] begin(): card mount failed",
        "Camera Ready! Open http://192.168.178.106 or http://pantilt-cam.local",
    ]
    info = bt.find_boot_info(log)
    assert info["version"] == "0.2.0-stepper"
    assert info["ip"] == "192.168.178.106"
    assert info["ready"]
    assert len(info["errors"]) == 2
    assert info["panic"] == []


def test_find_boot_info_panic():
    info = bt.find_boot_info(["Guru Meditation Error: Core  1 panic'ed (LoadProhibited)", "Backtrace: 0x4200"])
    assert len(info["panic"]) == 2
    assert not info["ready"] and info["ip"] is None
