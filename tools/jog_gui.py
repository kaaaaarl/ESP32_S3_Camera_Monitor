"""Small jog window for the stepper pan/tilt camera (tkinter, no extra dependencies).

Usage:
  uv run python tools/jog_gui.py [--host 192.168.178.106] [--user U --password P]
  uv run python tools/jog_gui.py --selftest     # connect, print one STATE, quit (no motion)

Hold a button (or an arrow key: Left/Right = yaw -/+, Up/Down = pitch +/-) to jog one joint;
release to stop. While held, `JOY` is resent every 100 ms at the slider speed; release, leaving
the button or the window losing focus sends `JOY 0 0`. Only one axis moves at a time. Esc = STOP.
Angles are joint degrees. Protocol: docs/PROTOCOL.md. Credentials default to
AUTH_USERNAME / AUTH_PASSWORD from secrets.h (via tools/board_test.py).
"""

from __future__ import annotations

import argparse
import queue
import sys
import threading
import time
import tkinter as tk
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import board_test as bt  # noqa: E402  (sibling module: credentials, BoardWS, parse_state)

DEFAULT_HOST = "192.168.178.106"
REPEAT_MS = 100       # JOY resend interval while held (board timeout is 500 ms)
POLL_MS = 50          # UI poll for new events / worker results
STALE_S = 4.0         # no line for this long -> treat the connection as dead (PROTOCOL.md)
KEY_RELEASE_MS = 40   # X11 auto-repeat sends release+press pairs: wait before stopping
KEYS = {"Left": (-1, 0), "Right": (1, 0), "Up": (0, 1), "Down": (0, -1)}


def fmt_mask(mask: int) -> str:
    names = [n for bit, n in ((bt.YAW, "yaw"), (bt.PITCH, "pitch")) if mask & bit]
    return "+".join(names) or "-"


def fmt_state(st: bt.State) -> str:
    return (f"Yaw {st.yaw:6.1f}°   Pitch {st.pitch:6.1f}°   "
            f"moving: {fmt_mask(st.moving)}   coils: {fmt_mask(st.powered)}")


def describe_error(e: Exception) -> str:
    code = getattr(e, "status_code", None)
    if code is not None:
        msg = f"handshake rejected with HTTP {code}"
        return msg + (" (wrong credentials)" if code == 401 else "")
    return f"{type(e).__name__}: {e}" if str(e) else type(e).__name__


def open_ws(host: str, user: str, password: str) -> bt.BoardWS:
    """Resolve host[:port] (with a timeout) and open the control WebSocket."""
    name, sep, port = host.partition(":")
    ip = bt.resolve(name)
    if ip is None:
        msg = f"cannot resolve {name}"
        if name.endswith(".local"):
            msg += " (mDNS on Windows is flaky: use the IP)"
        raise ConnectionError(msg)
    return bt.BoardWS(f"ws://{ip}{sep}{port}/ws", user, password, timeout=5.0)


class JogApp:
    def __init__(self, root: tk.Tk, host: str, user: str, password: str):
        self.root, self.host, self.user, self.password = root, host, user, password
        self.ws: bt.BoardWS | None = None
        self.connecting = False
        self.ev_idx = 0
        self.hello: str | None = None
        self.last_rx = 0.0
        self.jog: tuple[int, int] | None = None   # (yaw sign, pitch sign) while held
        self.jog_source: str | None = None        # "button" or the keysym
        self.repeat_id: str | None = None
        self.pending_release: tuple[str, str] | None = None  # (keysym, after id)
        self.ui_q: queue.Queue = queue.Queue()

        root.title(f"Jog - {host}")
        self._build()
        root.bind("<KeyPress>", self.on_key_press)
        root.bind("<KeyRelease>", self.on_key_release)
        root.bind("<FocusOut>", lambda e: root.after(50, self._check_focus))
        root.bind("<ButtonPress-1>", self._on_click, add="+")
        root.bind("<Escape>", lambda e: self.cmd_stop())
        root.protocol("WM_DELETE_WINDOW", self.on_close)

        self.connect()
        root.after(POLL_MS, self.poll)

    # -- UI --------------------------------------------------------------------------
    def _build(self) -> None:
        r = self.root
        top = tk.Frame(r)
        top.pack(fill="x", padx=8, pady=(8, 2))
        self.status = tk.Label(top, text="", anchor="w", fg="gray30")
        self.status.pack(side="left", fill="x", expand=True)
        tk.Button(top, text="Reconnect", command=self.connect).pack(side="right")

        self.state_lbl = tk.Label(r, text="no STATE yet", font=("Consolas", 13), anchor="w")
        self.state_lbl.pack(fill="x", padx=8, pady=4)

        pad = tk.Frame(r)
        pad.pack(pady=6)
        big = dict(width=10, height=3, font=("Segoe UI", 12, "bold"))
        for text, (y, p), row, col in (("Pitch +", (0, 1), 0, 1), ("Yaw −", (-1, 0), 1, 0),
                                       ("Yaw +", (1, 0), 1, 2), ("Pitch −", (0, -1), 2, 1)):
            b = tk.Button(pad, text=text, **big)
            b.grid(row=row, column=col, padx=3, pady=3)
            b.bind("<ButtonPress-1>", lambda e, y=y, p=p: self.start_jog(y, p, "button"))
            b.bind("<ButtonRelease-1>", lambda e: self.stop_jog("button"))
            b.bind("<Leave>", lambda e: self.stop_jog("button"))

        self.speed = tk.Scale(r, from_=5, to=100, orient="horizontal", label="Speed %",
                              length=300, takefocus=0)
        self.speed.set(30)
        self.speed.pack(pady=2)
        self.speed.bind("<ButtonRelease-1>", lambda e: self.root.focus_set())

        cmds = tk.Frame(r)
        cmds.pack(pady=4)
        tk.Button(cmds, text="STOP", width=9, fg="red", command=self.cmd_stop).pack(side="left", padx=3)
        tk.Button(cmds, text="HOME", width=9, command=lambda: self.run_cmd("HOME", stop_jog=True)).pack(side="left", padx=3)
        tk.Button(cmds, text="RELEASE", width=9, command=lambda: self.run_cmd("RELEASE")).pack(side="left", padx=3)

        go = tk.Frame(r)
        go.pack(pady=4)
        tk.Label(go, text="Yaw°").pack(side="left")
        self.goto_yaw = tk.Entry(go, width=7)
        self.goto_yaw.insert(0, "0")
        self.goto_yaw.pack(side="left", padx=(2, 8))
        tk.Label(go, text="Pitch°").pack(side="left")
        self.goto_pitch = tk.Entry(go, width=7)
        self.goto_pitch.insert(0, "0")
        self.goto_pitch.pack(side="left", padx=(2, 8))
        tk.Button(go, text="GOTO", width=8, command=self.cmd_goto).pack(side="left")
        for e in (self.goto_yaw, self.goto_pitch):
            e.bind("<Return>", lambda ev: self.cmd_goto())

        self.msg_lbl = tk.Label(r, text="", anchor="w", fg="gray30")
        self.msg_lbl.pack(fill="x", padx=8, pady=(2, 8))

    def set_status(self, text: str, color: str = "gray30") -> None:
        self.status.config(text=text, fg=color)

    def msg(self, text: str) -> None:
        self.msg_lbl.config(text=text)

    def _on_click(self, e) -> None:
        if not isinstance(e.widget, tk.Entry):  # leave the GOTO entries -> arrows jog again
            self.root.focus_set()

    def _check_focus(self) -> None:
        try:
            focused = self.root.focus_get()
        except KeyError:
            focused = None
        if focused is None:  # window lost focus while a key/button may be held
            self.stop_jog()

    # -- connection ------------------------------------------------------------------
    def connected(self) -> bool:
        return self.ws is not None and not self.ws.closed

    def connect(self) -> None:
        if self.connecting:
            return
        self.connecting = True
        self.stop_jog()
        old, self.ws = self.ws, None
        self.set_status(f"connecting to ws://{self.host}/ws ...", "darkorange")

        def work():
            if old is not None:
                old.close()
            try:
                self.ui_q.put(("connected", open_ws(self.host, self.user, self.password)))
            except Exception as e:
                self.ui_q.put(("error", describe_error(e)))

        threading.Thread(target=work, daemon=True).start()

    def send(self, line: str) -> bool:
        ws = self.ws
        if ws is None or ws.closed:
            return False
        try:
            ws.send(line)
            return True
        except Exception as e:
            self.msg(f"send {line!r} failed: {describe_error(e)}")
            return False

    def poll(self) -> None:
        try:
            while True:
                kind, val = self.ui_q.get_nowait()
                if kind == "connected":
                    self.connecting = False
                    self.ws, self.ev_idx, self.hello = val, 0, None
                    self.last_rx = time.monotonic()
                    self.set_status(f"connected to {self.host}", "darkgreen")
                elif kind == "error":
                    self.connecting = False
                    self.set_status(f"connect failed: {val}", "red")
                elif kind == "msg":
                    self.msg(val)
        except queue.Empty:
            pass

        ws = self.ws
        if ws is not None:
            with ws.cv:
                new = ws.events[self.ev_idx:]
                self.ev_idx = len(ws.events)
                if self.ev_idx > 5000:  # only this window reads events: keep the list short
                    del ws.events[:self.ev_idx]
                    self.ev_idx = 0
            latest = None
            for t, line in new:
                self.last_rx = t
                if line.startswith("HELLO"):
                    self.hello = line.split(" ", 1)[1] if " " in line else "?"
                    self.set_status(f"connected to {self.host}, firmware {self.hello}", "darkgreen")
                elif line.startswith("LIMIT"):
                    self.msg(line)
                st = bt.parse_state(line)
                if st is not None:
                    latest = st
            if latest is not None:
                self.state_lbl.config(text=fmt_state(latest))
            if ws.closed:
                self.jog = self.jog_source = None
                hint = "" if self.hello else " (closed before HELLO: wrong credentials?)"
                self.set_status(f"disconnected: {ws.closed}{hint}", "red")
                self.ws = None
                threading.Thread(target=ws.close, daemon=True).start()
            elif time.monotonic() - self.last_rx > STALE_S:
                self.set_status(f"no data for {time.monotonic() - self.last_rx:.0f} s "
                                "(connection dead? press Reconnect)", "red")
            elif self.hello:
                self.set_status(f"connected to {self.host}, firmware {self.hello}", "darkgreen")
        self.root.after(POLL_MS, self.poll)

    # -- jogging ---------------------------------------------------------------------
    def start_jog(self, yaw: int, pitch: int, source: str) -> None:
        if self.jog is not None:  # one axis at a time: the first held control wins
            return
        if not self.connected():
            self.msg("not connected")
            return
        self.jog, self.jog_source = (yaw, pitch), source
        self._send_joy()

    def _send_joy(self) -> None:
        self.repeat_id = None
        if self.jog is None:
            return
        s = self.speed.get() / 100.0
        y, p = self.jog
        if not self.send(f"JOY {round(y * s, 2):g} {round(p * s, 2):g}"):
            self.jog = self.jog_source = None
            return
        self.repeat_id = self.root.after(REPEAT_MS, self._send_joy)

    def stop_jog(self, source: str | None = None) -> None:
        """Stop jogging; with a source only if that control started the jog."""
        if self.jog is None or (source is not None and source != self.jog_source):
            return
        self.jog = self.jog_source = None
        if self.repeat_id is not None:
            self.root.after_cancel(self.repeat_id)
            self.repeat_id = None
        self.send("JOY 0 0")

    def on_key_press(self, e):
        if e.keysym not in KEYS:
            return None
        if self.pending_release and self.pending_release[0] == e.keysym:
            self.root.after_cancel(self.pending_release[1])  # auto-repeat release+press pair
            self.pending_release = None
            return "break"
        if self.jog_source == e.keysym:  # auto-repeat press (Windows): already jogging
            return "break"
        try:
            if isinstance(self.root.focus_get(), tk.Entry):  # arrows move the cursor there
                return None
        except KeyError:
            pass
        self.start_jog(*KEYS[e.keysym], e.keysym)
        return "break"

    def on_key_release(self, e) -> None:
        if e.keysym != self.jog_source:
            return
        if self.pending_release:
            self.root.after_cancel(self.pending_release[1])

        def fire(k=e.keysym):
            self.pending_release = None
            self.stop_jog(k)

        self.pending_release = (e.keysym, self.root.after(KEY_RELEASE_MS, fire))

    # -- commands --------------------------------------------------------------------
    def run_cmd(self, line: str, stop_jog: bool = False) -> None:
        if stop_jog:
            self.stop_jog()
        ws = self.ws
        if ws is None or ws.closed:
            self.msg("not connected")
            return
        self.msg(f"-> {line}")

        def work():
            try:
                toks = ws.command(line, timeout=3.0)
                self.ui_q.put(("msg", " ".join(["OK", line.split()[0].upper(), *toks])))
            except Exception as e:
                self.ui_q.put(("msg", f"{line}: {e}"))

        threading.Thread(target=work, daemon=True).start()

    def cmd_stop(self) -> None:
        self.run_cmd("STOP", stop_jog=True)

    def cmd_goto(self) -> None:
        try:
            y = float(self.goto_yaw.get().replace(",", "."))
            p = float(self.goto_pitch.get().replace(",", "."))
        except ValueError:
            self.msg("GOTO: enter two numbers (joint degrees)")
            return
        self.root.focus_set()
        self.run_cmd(f"GOTO {y:g} {p:g}", stop_jog=True)

    def on_close(self) -> None:
        self.stop_jog()
        ws, self.ws = self.ws, None
        if ws is not None:
            if not ws.closed:
                try:
                    ws.send("JOY 0 0")
                except Exception:
                    pass
            ws.close()
        self.root.destroy()


def selftest(host: str, user: str, password: str) -> int:
    """Connect, print HELLO + one STATE, disconnect. Sends only PING and STATUS (no motion)."""
    print(f"connecting to ws://{host}/ws as user {user!r}")
    try:
        ws = open_ws(host, user, password)
    except Exception as e:
        print(f"FAIL connect: {describe_error(e)}")
        return 1
    try:
        hello = ws.wait_event(lambda s: s.startswith("HELLO"), 3.0)
        print(hello or "no HELLO within 3 s")
        ws.command("PING")
        print("OK PING")
        st = ws.fresh_state()
        print(fmt_state(st))
        return 0 if hello else 1
    except Exception as e:
        print(f"FAIL: {describe_error(e)}")
        return 1
    finally:
        ws.close()


def main(argv: list[str] | None = None) -> int:
    if hasattr(sys.stdout, "reconfigure"):
        sys.stdout.reconfigure(encoding="utf-8", errors="replace")
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--host", default=DEFAULT_HOST, help=f"board IP or host name[:port] (default {DEFAULT_HOST})")
    ap.add_argument("--user", default=None, help="login user (default: AUTH_USERNAME from secrets.h)")
    ap.add_argument("--password", default=None, help="login password (default: AUTH_PASSWORD from secrets.h)")
    ap.add_argument("--selftest", action="store_true", help="connect, print one STATE, quit (no motion, no window)")
    args = ap.parse_args(argv)

    user, password, _src = bt.load_credentials()
    if args.user is not None:
        user = args.user
    if args.password is not None:
        password = args.password

    if args.selftest:
        return selftest(args.host, user, password)
    root = tk.Tk()
    JogApp(root, args.host, user, password)
    root.mainloop()
    return 0


if __name__ == "__main__":
    sys.exit(main())
