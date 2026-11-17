#!/usr/bin/env python3
"""Capture C152 validation events on macOS without toggling DTR/RTS."""

import argparse
from datetime import datetime
import time

import serial
from serial.tools import list_ports


def watch(serial_number, seconds):
    deadline = time.monotonic() + seconds
    event_count = 0
    while time.monotonic() < deadline:
        port = next((
            info.device for info in list_ports.comports()
            if info.device.startswith("/dev/cu.usbmodem")
            and (info.vid, info.pid) == (0x303A, 0x1001)
            and (info.serial_number or "").upper() == serial_number.upper()
        ), None)
        if port is None:
            time.sleep(0.25)
            continue

        connection = serial.Serial(
            baudrate=115200, timeout=0.25, exclusive=True,
            rtscts=False, dsrdtr=False,
        )
        connection.port = port
        connection.dtr = False
        connection.rts = False
        pending = b""
        try:
            with connection:
                print(f"[listening on {port} with DTR/RTS cleared]", flush=True)
                while time.monotonic() < deadline:
                    pending += connection.read_until(size=512)
                    if not pending.endswith(b"\n") and len(pending) < 512:
                        continue
                    if pending.startswith(b"C152 ") and pending.endswith(b"\n"):
                        event_count += 1
                        stamp = datetime.now().astimezone().isoformat(timespec="seconds")
                        print(stamp, pending.decode("ascii", errors="replace").strip(), flush=True)
                    pending = b""
        except (serial.SerialException, OSError) as error:
            print(f"[serial unavailable, waiting for the same device: {error}]", flush=True)
            time.sleep(0.25)
    return 0 if event_count else 2


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--serial-number", required=True, help="Espressif USB serial number")
    parser.add_argument("--seconds", type=float, default=45)
    args = parser.parse_args()
    raise SystemExit(watch(args.serial_number, args.seconds))
