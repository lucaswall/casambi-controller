#!/usr/bin/env python3
"""Bounded, non-interactive serial capture.

`pio device monitor` needs a TTY on stdin and dies with termios.error without one
(platformio-core#5113), leaving an orphan holding the port. This reads for a fixed time
and always closes.

    tools/serial_log.py                 8 s at 115200
    tools/serial_log.py -s 20 -o        20 s, also written to logs/

The board's USB is a CH340 or CP210x bridge whose DTR and RTS lines drive the ESP32's
reset and boot-mode pins through the usual two-transistor circuit. Opening the port must
not reset a running board (see open_port). To see the boot banner, pass --reset (`make run`
does) or press the board's reset button during a capture.
"""

import argparse
import datetime
import errno
import glob
import os
import sys
import time

REPO = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
PORT_GLOBS = ("/dev/ttyUSB*", "/dev/ttyACM*",
              "/dev/cu.usbserial*", "/dev/cu.wchusbserial*", "/dev/cu.SLAB_USBtoUART*")


def import_serial():
    """PlatformIO bundles pyserial; a system python3 usually does not. Ask pio where its
    interpreter is rather than hardcoding a path that changes on every upgrade."""
    try:
        import serial
        return serial
    except ImportError:
        pass

    if os.environ.get("_SERIAL_LOG_REEXEC"):
        sys.exit("error: no pyserial. fix: pip install pyserial")

    import json
    import subprocess
    try:
        out = subprocess.run(["pio", "system", "info", "--json-output"],
                             capture_output=True, text=True, timeout=60, check=True).stdout
        python_exe = json.loads(out)["python_exe"]["value"]
    except Exception:
        sys.exit("error: no pyserial and PlatformIO could not be queried. "
                 "fix: pip install pyserial")

    os.environ["_SERIAL_LOG_REEXEC"] = "1"
    os.execv(python_exe, [python_exe, os.path.abspath(__file__)] + sys.argv[1:])


def find_port(explicit):
    """None while the board is absent: not plugged in yet."""
    if explicit:
        return explicit if os.path.exists(explicit) else None
    found = [p for pattern in PORT_GLOBS for p in sorted(glob.glob(pattern))]
    if len(found) > 1:
        sys.exit("error: several candidate ports, pass --port:\n  " + "\n  ".join(found))
    return found[0] if found else None


def open_port(serial, port, baud):
    ser = serial.Serial()
    ser.port, ser.baudrate, ser.timeout = port, baud, 0.2
    # DTR and RTS drive EN and GPIO0 through the board's auto-reset transistors: DTR clear with
    # RTS set holds EN low (reset); DTR set with RTS clear holds GPIO0 low, which only matters
    # at the moment of a reset. The OS asserts both on open, which resets nothing. Releasing RTS
    # first and DTR second never passes through the reset state, and ends with GPIO0 free, so a
    # crash during the capture reboots into the firmware rather than the ROM bootloader.
    ser.dtr = True
    ser.rts = True
    ser.open()
    ser.rts = False
    ser.dtr = False
    return ser


def reset(ser):
    """esptool's hard reset: RTS alone holds EN low. open_port left DTR clear, so GPIO0 is high
    on release and the board boots the firmware, not the ROM bootloader."""
    ser.rts = True
    time.sleep(0.1)
    ser.rts = False


def main():
    ap = argparse.ArgumentParser(description=__doc__,
                                 formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("-p", "--port", help="serial device (default: autodetect)")
    ap.add_argument("-b", "--baud", type=int, default=115200)
    ap.add_argument("-s", "--seconds", type=float, default=8.0)
    ap.add_argument("-t", "--timestamp", action="store_true")
    ap.add_argument("-r", "--reset", action="store_true",
                    help="reset the board once the port is open, to capture the boot banner")
    ap.add_argument("-o", "--out", nargs="?", const="", metavar="FILE",
                    help="also write to FILE, or a timestamped file under logs/")
    args = ap.parse_args()

    serial = import_serial()
    baud = args.baud

    sink = None
    if args.out is not None:
        path = args.out
        if not path:
            stamp = datetime.datetime.now().strftime("%Y%m%d-%H%M%S")
            os.makedirs(os.path.join(REPO, "logs"), exist_ok=True)
            path = os.path.join(REPO, "logs", f"serial-{stamp}-{baud}.log")
        sink = open(path, "w", encoding="utf-8")
        print(f"# logging to {path}", file=sys.stderr)

    start = time.time()
    deadline = start + args.seconds
    pending = b""
    ser = None
    opened = False
    shown = None  # the last open status printed, so each is printed once

    def note(msg):
        stamp = f"[{time.time() - start:7.3f}] " if args.timestamp else ""
        print(f"# {stamp}{msg}", file=sys.stderr, flush=True)
        if sink:
            sink.write(f"# {stamp}{msg}\n")
            sink.flush()

    def emit(raw):
        # A capture that starts mid-line, or spans a reset, yields partial UTF-8. Decode
        # leniently rather than losing the rest of the line to an exception.
        text = raw.decode("utf-8", errors="replace").rstrip("\r")
        if args.timestamp:
            text = f"[{time.time() - start:7.3f}] {text}"
        print(text, flush=True)
        if sink:
            sink.write(text + "\n")
            sink.flush()

    try:
        while time.time() < deadline:
            if ser is None:
                port = find_port(args.port)
                status = "waiting for the board to enumerate"
                if port:
                    try:
                        ser = open_port(serial, port, baud)
                    except (serial.SerialException, OSError) as e:
                        status = f"{port}: {e}"
                        # Not fatal at once: udev sets the group a moment after the node appears.
                        if e.errno == errno.EACCES:
                            status += (". fix: sudo usermod -aG dialout $USER and log in again, "
                                       "or install PlatformIO's 99-platformio-udev.rules")
                if ser is None:
                    if status != shown:
                        note(status)
                        shown = status
                    time.sleep(0.2)
                    continue
                note(f"{port} @ {baud}")
                shown = None
                if args.reset and not opened:
                    reset(ser)
                opened = True

            try:
                chunk = ser.read(4096)
            except (serial.SerialException, OSError):
                ser.close()
                ser = None
                if pending:
                    emit(pending)
                    pending = b""
                note("port dropped (unplugged?); reopening")
                continue
            if not chunk:
                continue
            pending += chunk
            *lines, pending = pending.split(b"\n")
            for raw in lines:
                emit(raw)
        # A quiet board is not a failure; a port that never opened is.
        if not opened:
            sys.exit(f"error: no serial port opened in {args.seconds:g} s")
    finally:
        if pending:
            emit(pending)
        if ser:
            ser.close()
        if sink:
            sink.close()


if __name__ == "__main__":
    main()
