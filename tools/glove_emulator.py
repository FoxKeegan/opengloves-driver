#!/usr/bin/env python3
"""
LucidGloves hardware emulator.

Creates a pseudo-terminal that behaves like a glove's USB serial port: it streams the same lines the
lucidgloves firmware sends (alpha or legacy encoding), and prints whatever the driver writes back
(force feedback / haptics).

Point the driver at the printed path (or use --link to get a stable one):

    ./glove_emulator.py --link /tmp/lucidgloves-right
    # SteamVR settings: communication_serial.right_port = "/tmp/lucidgloves-right"

No hardware, root or kernel modules needed.
"""
import argparse
import math
import os
import select
import sys
import termios
import time
import tty

ANALOG_MAX = 4095


def encode_alpha(fingers, joy_x, joy_y, buttons, splay=None):
    # Mirrors firmware/lucidgloves-firmware/src/Encoding/AlphaEncoding.cpp
    trigger = (fingers[1] - ANALOG_MAX // 2) * 2 if fingers[1] > ANALOG_MAX // 2 else 0
    s = "A%dB%dC%dD%dE%dF%dG%dP%d" % (*fingers, joy_x, joy_y, trigger)
    for key, name in zip("HIJKLMNO", ["joy", "trigger", "a", "b", "grab", "pinch", "menu", "calib"]):
        if buttons.get(name):
            s += key
    if splay is not None:
        s += "(AB)%d(BB)%d(CB)%d(DB)%d(EB)%d" % tuple(splay)
    return s + "\n"


def encode_legacy(fingers, joy_x, joy_y, buttons, splay=None):
    # Mirrors firmware/lucidgloves-firmware/src/Encoding/LegacyEncoding.cpp
    flags = [buttons.get(n, False) for n in ["joy", "trigger", "a", "b", "grab", "pinch"]]
    return "&".join(str(int(v)) for v in [*fingers, joy_x, joy_y, *flags]) + "\n"


def describe_output(line):
    """Pretty-print what the driver sent (alpha: A-E servo curls 0-1000, F/G/H haptic freq/duration/amplitude)."""
    if not line:
        return None
    if "&" in line:
        return "legacy: " + line
    parts = {}
    key = None
    num = ""
    for ch in line + "\0":
        if ch.isalpha() or ch == "\0":
            if key is not None and num:
                parts[key] = num
            key, num = (ch if ch != "\0" else None), ""
        else:
            num += ch
    servo = [parts.get(k) for k in "ABCDE"]
    out = []
    if any(v is not None for v in servo):
        out.append("force feedback thumb..pinky = " + " ".join(v or "-" for v in servo))
    if "F" in parts or "G" in parts or "H" in parts:
        out.append("haptic freq=%s dur=%s amp=%s" % (parts.get("F"), parts.get("G"), parts.get("H")))
    return "; ".join(out) if out else "raw: " + line


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--encoding", choices=["alpha", "legacy"], default="alpha")
    ap.add_argument("--rate", type=float, default=67.0, help="packets per second (firmware default loop ~15ms)")
    ap.add_argument("--link", help="create a symlink to the pty at this path (e.g. /tmp/lucidgloves-left)")
    ap.add_argument("--splay", action="store_true", help="include splay values (alpha only)")
    ap.add_argument("--static", type=int, metavar="CURL", help="hold all fingers at this value instead of animating")
    ap.add_argument("--calibrate-after", type=float, metavar="SECONDS",
                    help="hold the calibration button (O) for 2s after this many seconds")
    ap.add_argument("--duration", type=float, help="exit after this many seconds")
    ap.add_argument("--quiet", action="store_true", help="don't print received lines")
    args = ap.parse_args()

    master, slave = os.openpty()
    tty.setraw(master)
    os.set_blocking(master, False)
    # raw slave too, so the driver's own termios setup is the only thing that matters
    tty.setraw(slave)
    path = os.ttyname(slave)

    if args.link:
        try:
            os.unlink(args.link)
        except FileNotFoundError:
            pass
        os.symlink(path, args.link)

    print("emulated glove on %s%s (%s encoding, %.0f Hz)" % (
        path, " -> " + args.link if args.link else "", args.encoding, args.rate), flush=True)

    encode = encode_alpha if args.encoding == "alpha" else encode_legacy
    period = 1.0 / args.rate
    start = time.monotonic()
    next_send = start
    rx = b""
    sent = 0

    try:
        while True:
            now = time.monotonic()
            t = now - start
            if args.duration is not None and t > args.duration:
                break

            if now >= next_send:
                if args.static is not None:
                    fingers = [args.static] * 5
                else:
                    # each finger curls in and out with a phase offset
                    fingers = [int((math.sin(t * 2.0 + i * 0.6) * 0.5 + 0.5) * ANALOG_MAX) for i in range(5)]
                joy_x = int((math.cos(t) * 0.5 + 0.5) * ANALOG_MAX)
                joy_y = int((math.sin(t) * 0.5 + 0.5) * ANALOG_MAX)
                phase = int(t) % 8
                buttons = {
                    "a": phase == 1, "b": phase == 2, "joy": phase == 3, "menu": phase == 4,
                    "trigger": fingers[1] > ANALOG_MAX * 0.75,
                    "grab": sum(fingers[2:]) / 3 > ANALOG_MAX * 0.75,
                    "pinch": fingers[0] > ANALOG_MAX * 0.75 and fingers[1] > ANALOG_MAX * 0.75,
                    "calib": args.calibrate_after is not None and args.calibrate_after <= t < args.calibrate_after + 2,
                }
                splay = [int((math.sin(t + i) * 0.5 + 0.5) * ANALOG_MAX) for i in range(5)] if args.splay else None
                try:
                    os.write(master, encode(fingers, joy_x, joy_y, buttons, splay).encode())
                    sent += 1
                except BlockingIOError:
                    pass
                except OSError:
                    pass  # nobody has the port open; data is dropped like a real UART
                next_send += period
                if next_send < now:
                    next_send = now + period

            r, _, _ = select.select([master], [], [], max(0.0, next_send - time.monotonic()))
            if r:
                try:
                    rx += os.read(master, 4096)
                except OSError:
                    rx = b""
                while b"\n" in rx:
                    line, rx = rx.split(b"\n", 1)
                    text = line.decode(errors="replace").strip()
                    desc = describe_output(text)
                    if desc and not args.quiet:
                        print("[%7.2fs] driver -> glove: %s" % (t, desc), flush=True)
    except KeyboardInterrupt:
        pass
    finally:
        if args.link:
            try:
                os.unlink(args.link)
            except OSError:
                pass
        print("sent %d packets" % sent, flush=True)


if __name__ == "__main__":
    sys.exit(main())
