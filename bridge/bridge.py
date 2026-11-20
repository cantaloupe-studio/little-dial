#!/usr/bin/env python3
"""Mac bridge for an M5Stack StopWatch C152 quota dial. No model requests, no cloud service."""
import argparse
import asyncio
import fcntl
import json
import logging
from logging.handlers import RotatingFileHandler
import math
import os
from pathlib import Path
import queue
import signal
import struct
import threading
import time
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from urllib.parse import urlparse
import zlib

import serial
from serial.tools import list_ports
from usage_probe import read_limits, quota_buckets

ROOT = Path(__file__).resolve().parents[1]
RUNTIME = ROOT / "runtime"
STATES = {"idle", "thinking", "working", "waiting", "done", "error"}
AGENTS = {"codex", "astra", "sol", "claude", "terra"}
LOG = logging.getLogger("stopwatch-dial")
# Written by the dial-feed mod in Claude Code (and its status line in the terminal).
CLAUDE_FEED = Path.home() / ".claude" / "rate-limits.json"
CLAUDE_WINDOWS = (("five_hour", "primary", 300), ("seven_day", "secondary", 10080))
# The dial-feed mod writes one file per Claude Code session: {"running", "msg", "at"}.
CLAUDE_TURNS = Path.home() / ".claude" / "dial"
# Codex writes task_started / task_complete into its session logs; a log whose last one
# is task_started, touched in the last ten minutes, means Codex is working right now.
CODEX_SESSIONS = Path.home() / ".codex" / "sessions"
# Bluetooth link, used when the USB cable is not plugged in. Same JSON lines as serial.
DIAL_SERVICE = "6c696c69-6469-616c-0000-000000000001"
DIAL_RX = "6c696c69-6469-616c-0000-000000000002"
DIAL_TX = "6c696c69-6469-616c-0000-000000000003"


def valid_number(value):
    return isinstance(value, (int, float)) and not isinstance(value, bool) and math.isfinite(value)


def normalize(result):
    """Preserve buckets and missing values; never infer quota from tokens."""
    windows = []
    for key, bucket in quota_buckets(result):
        if not isinstance(bucket, dict):
            continue
        identifier = str(bucket.get("limitId") or key or "quota")[:47]
        for slot in ("primary", "secondary"):
            item = bucket.get(slot)
            if not isinstance(item, dict):
                continue
            used = item.get("usedPercent")
            minutes = item.get("windowDurationMins")
            reset = item.get("resetsAt")
            windows.append({
                "bucket": identifier,
                "slot": slot,
                "used": used if valid_number(used) and used >= 0 else None,
                "minutes": int(minutes) if valid_number(minutes) and minutes > 0 else None,
                "reset": int(reset) if valid_number(reset) and reset > 0 else None,
            })
    # Device has eight pages. Never silently hide additional buckets.
    if len(windows) > 8:
        raise ValueError("more than eight quota windows")
    return windows


def claude_windows(path=CLAUDE_FEED, now=None):
    """Claude's 5-hour and weekly windows, as last reported to Claude Code."""
    try:
        data = json.loads(path.read_text())
    except (OSError, ValueError):
        return []
    at = data.get("at") if isinstance(data, dict) else None
    # A reading older than a week says nothing about the current windows.
    if not valid_number(at) or (now or time.time()) - at > 7 * 86400:
        return []
    limits = data.get("rate_limits")
    if not isinstance(limits, dict):
        return []
    windows = []
    for kind, slot, minutes in CLAUDE_WINDOWS:
        item = limits.get(kind)
        if not isinstance(item, dict):
            continue
        used, reset = item.get("used_percentage"), item.get("resets_at")
        windows.append({
            "bucket": "claude",
            "slot": slot,
            "used": used if valid_number(used) and used >= 0 else None,
            "minutes": minutes,
            "reset": int(reset) if valid_number(reset) and reset > 0 else None,
        })
    return windows


def codex_busy(root=CODEX_SESSIONS, now=None):
    now = now or time.time()
    for path in root.glob("*/*/*/rollout-*.jsonl"):
        try:
            if now - path.stat().st_mtime > 600:
                continue
            with path.open("rb") as log:
                log.seek(0, os.SEEK_END)
                log.seek(max(0, log.tell() - 262144))
                tail = log.read()
        except OSError:
            continue
        if tail.rfind(b'"task_started"') > tail.rfind(b'"task_complete"'):
            return True
    return False


def claude_turns(root=CLAUDE_TURNS, now=None):
    """(running, msg, last_active) across Claude Code sessions."""
    now = now or time.time()
    running, msg, last_active, newest = False, "", 0, 0
    for path in root.glob("*.json"):
        try:
            if now - path.stat().st_mtime > 86400:
                continue
            data = json.loads(path.read_text())
        except (OSError, ValueError):
            continue
        at = data.get("at") if isinstance(data, dict) else None
        if not valid_number(at):
            continue
        last_active = max(last_active, at)
        # The mod checks in on every model request and tool call; five silent minutes means the
        # window was closed mid-turn and never got to write its end.
        if data.get("running") is True and now - at < 300:
            running = True
            if at > newest:
                newest, msg = at, str(data.get("msg") or "")[:60]
    return running, msg, int(last_active)


def png_rgb(width, height, pixels):
    def chunk(name, data):
        return struct.pack(">I", len(data)) + name + data + struct.pack(">I", zlib.crc32(name + data) & 0xffffffff)
    rows = b"".join(b"\0" + pixels[y * width * 3:(y + 1) * width * 3] for y in range(height))
    return (b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", width, height, 8, 2, 0, 0, 0))
            + chunk(b"IDAT", zlib.compress(rows)) + chunk(b"IEND", b""))


class Bridge:
    def __init__(self, serial_number, interval=60):
        self.serial_number = serial_number
        self.interval = interval
        self.lock = threading.RLock()
        self.stop = threading.Event()
        self.refresh = threading.Event()
        self.commands = queue.Queue(maxsize=32)
        self.windows = []
        self.codex_windows = []
        self.fetched_at = 0
        self.provider_ok = False
        self.provider_error = None
        self.port = None
        self.device = None
        self.last_ack = 0
        self.last_ack_mono = 0
        self.sequence = 0
        self.event = int(time.time())
        self.last_status = None
        self.started_at = int(time.time())
        self.codex_busy = False
        self.claude = (False, "", 0)
        self.kick = threading.Event()  # state changed: send a snapshot now, not in five seconds

    def snapshot(self):
        with self.lock:
            self.sequence += 1
            return {"type": "snapshot", "seq": self.sequence, "now": int(time.time()),
                    "fetched_at": self.fetched_at, "provider_ok": self.provider_ok,
                    "windows": list(self.windows), "codex_busy": self.codex_busy,
                    "claude_running": self.claude[0], "claude_msg": self.claude[1],
                    "claude_last_active": self.claude[2]}

    def health(self):
        with self.lock:
            return {"service": "stopwatch-dial", "version": "1.0.0", "started_at": self.started_at,
                    "serial_port": self.port,
                    "device_connected": bool(self.port and time.monotonic() - self.last_ack_mono < 18),
                    "device": self.device, "last_device_ack": self.last_ack,
                    "provider_ok": self.provider_ok, "provider_error": self.provider_error,
                    "fetched_at": self.fetched_at,
                    "quota_age_seconds": int(time.time() - self.fetched_at) if self.fetched_at else None,
                    "windows": list(self.windows), "codex_busy": self.codex_busy, "last_status": self.last_status,
                    "refresh_interval_seconds": self.interval}

    def poll_usage(self):
        while not self.stop.is_set():
            self.refresh.clear()
            try:
                result, at = asyncio.run(read_limits())
                windows = normalize(result)
                with self.lock:
                    self.codex_windows = windows
                    self.windows = (windows + claude_windows())[:8]
                    self.fetched_at = int(at.timestamp())
                    self.provider_ok = True
                    self.provider_error = None
                LOG.info("Quota updated: %s", ", ".join(
                    "%s/%sm %s%% used" % (w["bucket"], w["minutes"], w["used"]) for w in self.windows) or "no quota windows supplied")
            except Exception as error:
                # Exception text may carry upstream identity details. Keep the class only.
                with self.lock:
                    self.windows = (self.codex_windows + claude_windows())[:8]
                    self.provider_ok = False
                    self.provider_error = type(error).__name__
                LOG.warning("Quota unavailable (%s); preserving last values as stale", type(error).__name__)
            deadline = time.monotonic() + self.interval
            while not self.stop.is_set() and not self.refresh.wait(min(0.5, max(0, deadline - time.monotonic()))):
                if time.monotonic() >= deadline:
                    break

    def watch_codex(self):
        while not self.stop.wait(2):
            busy = codex_busy()
            with self.lock:
                changed, self.codex_busy = busy != self.codex_busy, busy
            if changed:
                self.kick.set()

    def watch_claude(self):
        while not self.stop.wait(0.5):
            state = claude_turns()
            with self.lock:
                changed, self.claude = state[:2] != self.claude[:2], state
            if changed:
                self.kick.set()

    def find_port(self):
        matches = [p.device for p in list_ports.comports()
                   if p.device.startswith("/dev/cu.") and (p.vid, p.pid) == (0x303A, 0x1001)
                   and (p.serial_number or "").upper() == self.serial_number.upper()]
        return matches[0] if len(matches) == 1 else None

    @staticmethod
    def write(connection, message):
        raw = json.dumps(message, ensure_ascii=True, separators=(",", ":"), allow_nan=False).encode() + b"\n"
        if len(raw) > 4000:
            raise ValueError("serial message too long")
        # Small paced chunks also work with the stock HWCDC 256-byte RX queue.
        for start in range(0, len(raw), 96):
            connection.write(raw[start:start + 96])
            time.sleep(0.004)

    def serial_loop(self):
        while not self.stop.is_set():
            port = self.find_port()
            if not port:
                self.stop.wait(1)
                continue
            connection = serial.Serial(baudrate=115200, timeout=0.15, write_timeout=3,
                                       exclusive=True, rtscts=False, dsrdtr=False)
            connection.port = port
            connection.dtr = False
            connection.rts = False
            pending = b""
            identified = False
            capture = None
            try:
                with connection:
                    LOG.info("Serial open: %s; waiting for our firmware", port)
                    last_send = 0
                    while not self.stop.is_set():
                        now = time.monotonic()
                        if now - last_send >= (5 if identified else 2) or (identified and self.kick.is_set()):
                            self.kick.clear()
                            self.write(connection, self.snapshot() if identified else {"type": "hello"})
                            last_send = now
                        if identified:
                            try:
                                command, completion = self.commands.get_nowait()
                            except queue.Empty:
                                pass
                            else:
                                if command.get("type") == "screenshot":
                                    capture = completion
                                self.write(connection, command)
                        data = connection.read_until(b"\n", 4096)
                        if not data:
                            continue
                        pending += data
                        if len(pending) > 8192:
                            pending = b""
                            continue
                        if not pending.endswith(b"\n"):
                            continue
                        try:
                            message = json.loads(pending)
                        except (ValueError, UnicodeError):
                            pending = b""
                            continue
                        pending = b""
                        if message.get("type") == "screenshot":
                            size = message.get("length", 0)
                            width, height = message.get("width", 0), message.get("height", 0)
                            if not (0 < width <= 500 and 0 < height <= 500 and size == width * height * 3):
                                raise ValueError("invalid screenshot frame")
                            pixels = bytearray()
                            deadline = time.monotonic() + 20
                            while len(pixels) < size and time.monotonic() < deadline:
                                pixels.extend(connection.read(min(8192, size - len(pixels))))
                            if len(pixels) != size:
                                raise TimeoutError("incomplete screenshot")
                            if capture:
                                capture["image"] = png_rgb(width, height, bytes(pixels))
                                capture["ready"].set()
                                capture = None
                            continue
                        if message.get("firmware") == "stopwatch-dial-1.0":
                            if not identified:
                                LOG.info("C152 ready: %s x %s", message.get("width"), message.get("height"))
                                identified = True
                                last_send = 0
                            with self.lock:
                                self.port = port
                                self.device = message
                                self.last_ack = int(time.time())
                                self.last_ack_mono = time.monotonic()
                        if message.get("type") == "boot":
                            last_send = 0
            except (serial.SerialException, OSError, ValueError, TimeoutError) as error:
                LOG.warning("Serial disconnected (%s); retrying", type(error).__name__)
            finally:
                with self.lock:
                    self.port = None
                    self.last_ack_mono = 0
                if capture:
                    capture["ready"].set()
                # Status events are transient; do not replay old haptics on reconnect.
                while True:
                    try:
                        _, completion = self.commands.get_nowait()
                        if completion:
                            completion["ready"].set()
                    except queue.Empty:
                        break
            self.stop.wait(1)

    def ble_loop(self):
        asyncio.run(self.ble_main())

    @staticmethod
    async def ble_write(client, message):
        raw = json.dumps(message, ensure_ascii=True, separators=(",", ":"), allow_nan=False).encode() + b"\n"
        size = max(20, min(180, client.mtu_size - 3))
        for start in range(0, len(raw), size):
            await client.write_gatt_char(DIAL_RX, raw[start:start + size], response=True)

    async def ble_main(self):
        from bleak import BleakClient, BleakScanner
        while not self.stop.is_set():
            # USB is plugged in and talking: leave the dial to the cable.
            if self.port and not self.port.startswith("ble:"):
                await asyncio.sleep(2)
                continue
            try:
                # The dial advertises the Hardware Buddy service; ours is found by name.
                device = await BleakScanner.find_device_by_filter(
                    lambda d, ad: ad.local_name == "Claude Dial" or DIAL_SERVICE in [u.lower() for u in ad.service_uuids],
                    timeout=10)
            except Exception as error:
                LOG.warning("Bluetooth scan failed (%s)", type(error).__name__)
                await asyncio.sleep(10)
                continue
            if not device:
                continue
            pending = bytearray()
            lines = asyncio.Queue()

            def on_notify(_, data):
                pending.extend(data)
                while b"\n" in pending:
                    line, _, rest = bytes(pending).partition(b"\n")
                    pending[:] = rest
                    lines.put_nowait(line)

            try:
                async with BleakClient(device, timeout=15) as client:
                    await client.start_notify(DIAL_TX, on_notify)
                    LOG.info("Bluetooth open: %s; waiting for our firmware", device.name)
                    identified, last_send = False, 0
                    while not self.stop.is_set() and client.is_connected:
                        if self.port and not self.port.startswith("ble:"):
                            break
                        now = time.monotonic()
                        if now - last_send >= (5 if identified else 2) or (identified and self.kick.is_set()):
                            self.kick.clear()
                            await self.ble_write(client, self.snapshot() if identified else {"type": "hello"})
                            last_send = now
                        if identified:
                            try:
                                command, completion = self.commands.get_nowait()
                            except queue.Empty:
                                pass
                            else:
                                if command.get("type") == "screenshot":
                                    completion["ready"].set()  # too big for Bluetooth; USB only
                                else:
                                    await self.ble_write(client, command)
                        try:
                            raw = await asyncio.wait_for(lines.get(), 0.2)
                            message = json.loads(raw)
                        except (asyncio.TimeoutError, ValueError, UnicodeError):
                            continue
                        if message.get("firmware") == "stopwatch-dial-1.0":
                            if not identified:
                                LOG.info("C152 ready over Bluetooth")
                                identified, last_send = True, 0
                            with self.lock:
                                self.port = f"ble:{device.address}"
                                self.device = message
                                self.last_ack = int(time.time())
                                self.last_ack_mono = time.monotonic()
                        if message.get("type") == "boot":
                            last_send = 0
            except Exception as error:
                LOG.warning("Bluetooth disconnected (%s); retrying", type(error).__name__)
            finally:
                with self.lock:
                    if self.port and self.port.startswith("ble:"):
                        self.port = None
                        self.last_ack_mono = 0
            await asyncio.sleep(2)

    def enqueue(self, command, completion=None):
        if not self.health()["device_connected"]:
            raise ConnectionError("device offline")
        try:
            self.commands.put_nowait((command, completion))
        except queue.Full:
            raise ConnectionError("device queue full") from None


class Handler(BaseHTTPRequestHandler):
    server_version = "StopwatchDial/1.0"

    def log_message(self, fmt, *args):
        pass

    def response(self, code, body, content_type="application/json; charset=utf-8"):
        if not isinstance(body, bytes):
            body = json.dumps(body, ensure_ascii=False, allow_nan=False).encode()
        self.send_response(code)
        self.send_header("Content-Type", content_type)
        self.send_header("Content-Length", str(len(body)))
        self.send_header("Cache-Control", "no-store")
        self.end_headers()
        try:
            self.wfile.write(body)
        except (BrokenPipeError, ConnectionResetError):
            pass

    def do_GET(self):
        path = urlparse(self.path).path
        if path in ("/health", "/usage"):
            self.response(200, self.server.bridge.health())
        elif path == "/screenshot":
            capture = {"ready": threading.Event()}
            try:
                # One capture at a time keeps binary frames paired with their request.
                with self.server.capture_lock:
                    self.server.bridge.enqueue({"type": "screenshot"}, capture)
                    capture["ready"].wait(25)
                if "image" not in capture:
                    self.response(504, {"error": "screenshot unavailable"})
                else:
                    self.response(200, capture["image"], "image/png")
            except ConnectionError:
                self.response(503, {"error": "device offline"})
        else:
            self.response(404, {"error": "not found"})

    def do_POST(self):
        # Local API has no browser UI. Reject browser-originated writes.
        if self.headers.get("Origin") or self.headers.get("Sec-Fetch-Site"):
            self.response(403, {"error": "local applications only"})
            return
        try:
            self.connection.settimeout(5)
            size = int(self.headers.get("Content-Length", "0"))
            if size < 0 or size > 4096:
                raise ValueError("invalid body size")
            data = json.loads(self.rfile.read(size) or b"{}")
            if not isinstance(data, dict):
                raise ValueError("expected an object")
            path = urlparse(self.path).path
            bridge = self.server.bridge
            if path == "/refresh":
                bridge.refresh.set()
                self.response(202, {"queued": True})
            elif path == "/status":
                actor, state, note = data.get("agent", "codex"), data.get("state"), data.get("text", "")
                if not isinstance(actor, str) or actor not in AGENTS or not isinstance(state, str) or state not in STATES:
                    raise ValueError("unknown agent or state")
                if not isinstance(note, str) or len(note) > 160:
                    raise ValueError("text must be at most 160 characters")
                with bridge.lock:
                    bridge.event += 1
                    command = {"type": "status", "agent": actor, "state": state, "text": note, "event": bridge.event}
                    bridge.enqueue(command)
                    bridge.last_status = {"agent": actor, "state": state, "text": note, "sent_at": int(time.time())}
                self.response(202, {"queued": True, "event": command["event"]})
            elif path == "/panel":  # 诊断：重新初始化屏幕（白屏自救）
                bridge.enqueue({"type": "panel_init"})
                self.response(202, {"queued": True})
            elif path == "/play":
                sound, volume = data.get("sound", "daisy_c"), data.get("volume")
                if sound not in ("daisy_a", "daisy_c", "daisy_d", "ask"):
                    raise ValueError("unknown sound")
                if volume is not None and (not isinstance(volume, int) or isinstance(volume, bool) or not 0 <= volume <= 255):
                    raise ValueError("volume must be 0-255")
                command = {"type": "play", "sound": sound}
                if volume is not None:
                    command["volume"] = volume
                bridge.enqueue(command)
                self.response(202, {"queued": True})
            elif path == "/view":
                index = data.get("index", 0)
                if not isinstance(index, int) or isinstance(index, bool) or not 0 <= index < max(1, len(bridge.windows)):
                    raise ValueError("invalid page index")
                bridge.enqueue({"type": "view", "index": index})
                self.response(202, {"queued": True})
            else:
                self.response(404, {"error": "not found"})
        except (ValueError, UnicodeError) as error:
            self.response(400, {"error": str(error)[:120]})
        except ConnectionError:
            self.response(503, {"error": "device offline"})
        except TimeoutError:
            self.response(408, {"error": "request timeout"})


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--port", type=int, default=8765)
    parser.add_argument("--interval", type=int, default=60)
    parser.add_argument("--serial-number", required=True, help="你这块表的 USB 序列号（serial.tools.list_ports -v 里看）")
    args = parser.parse_args()
    RUNTIME.mkdir(exist_ok=True)
    lock = (RUNTIME / "bridge.lock").open("w")
    try:
        fcntl.flock(lock, fcntl.LOCK_EX | fcntl.LOCK_NB)
    except BlockingIOError:
        print("The StopWatch bridge is already running.")
        return 0
    handler = RotatingFileHandler(RUNTIME / "bridge.log", maxBytes=512_000, backupCount=2)
    logging.basicConfig(level=logging.INFO, format="%(asctime)s %(levelname)s %(message)s", handlers=[handler, logging.StreamHandler()])
    bridge = Bridge(args.serial_number, max(30, args.interval))
    server = ThreadingHTTPServer(("127.0.0.1", args.port), Handler)
    server.bridge = bridge
    server.capture_lock = threading.Lock()
    def shutdown(*_):
        bridge.stop.set()
        bridge.refresh.set()
        threading.Thread(target=server.shutdown, daemon=True).start()
    signal.signal(signal.SIGTERM, shutdown)
    signal.signal(signal.SIGINT, shutdown)
    threads = [threading.Thread(target=bridge.poll_usage, daemon=True),
               threading.Thread(target=bridge.serial_loop, daemon=True),
               threading.Thread(target=bridge.ble_loop, daemon=True),
               threading.Thread(target=bridge.watch_codex, daemon=True),
               threading.Thread(target=bridge.watch_claude, daemon=True)]
    for thread in threads:
        thread.start()
    LOG.info("Bridge listening at http://127.0.0.1:%d; refresh %ds", args.port, bridge.interval)
    try:
        server.serve_forever(poll_interval=0.25)
    finally:
        bridge.stop.set()
        bridge.refresh.set()
        for thread in threads:
            thread.join(timeout=48)
        server.server_close()
        LOG.info("Bridge stopped")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
