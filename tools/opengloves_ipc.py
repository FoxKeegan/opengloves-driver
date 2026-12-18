#!/usr/bin/env python3
"""
Talk to the OpenGloves driver's IPC endpoints on Linux.

On Windows these are named pipes (\\\\.\\pipe\\vrapplication\\...). The Linux driver exposes the same endpoints as
abstract unix domain sockets with the same names (@vrapplication/...), carrying the same binary structs, so any
program can drive them. This script doubles as a reference client and a test tool.

  ffb       force feedback: curl limits per finger, 0 (free) .. 1000 (fully locked)
            ./opengloves_ipc.py ffb right 1000 1000 1000 1000 1000
  calibrate pose calibration (same as the button in the OpenGloves UI)
            ./opengloves_ipc.py calibrate right start   (hold your hand in the glove's neutral pose, then)
            ./opengloves_ipc.py calibrate right stop
  input     feed finger/button data when communication_protocol = 2 ("named pipe")
            ./opengloves_ipc.py input right --curl 0.5 --buttons a,trigger --duration 3
  discover  tell the driver which tracked device index to follow (normally the overlay helper does this)
            ./opengloves_ipc.py discover right 3
  list      show which endpoints the driver is currently listening on
"""
import argparse
import math
import socket
import struct
import sys
import time

PIPES = {
    "ffb": "vrapplication/ffb/curl/{hand}",
    "calibrate": "vrapplication/functions/autocalibrate/{hand}",
    "input_v1": "vrapplication/input/glove/v1/{hand}",
    "input_v2": "vrapplication/input/glove/v2/{hand}",
    "discover": "vrapplication/discovery/{hand}",
}

# struct VRFFBData { int16 thumb, index, middle, ring, pinky; }
FFB_FORMAT = "<5h"
# struct CalibrationDataIn { uint8 start; }
CALIBRATE_FORMAT = "<B"
# struct ControllerDiscoveryPipeData { short controllerId; }
DISCOVER_FORMAT = "<h"
# struct VRInputDataVersion::v2 (x86-64 / MSVC & GCC layout, 120 bytes):
#   float flexion[5][4]; float splay[5]; float joyX, joyY;
#   bool joyButton, trgButton, aButton, bButton, grab, pinch, menu, calibrate; float trgValue;
INPUT_V2_FORMAT = "<20f5f2f8?f"
assert struct.calcsize(INPUT_V2_FORMAT) == 120


def connect(name):
    s = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
    try:
        s.connect("\0" + name)
    except (ConnectionRefusedError, FileNotFoundError):
        sys.exit("could not connect to @%s - is SteamVR running with the OpenGloves driver enabled for that hand?" % name)
    return s


def listening_endpoints():
    found = []
    try:
        with open("/proc/net/unix") as f:
            for line in f.readlines()[1:]:
                parts = line.split()
                if len(parts) >= 8 and parts[-1].startswith("@vrapplication/") and parts[5] == "01":  # state LISTEN
                    found.append(parts[-1])
    except OSError:
        pass
    return sorted(set(found))


BUTTONS = ["joy", "trigger", "a", "b", "grab", "pinch", "menu", "calibrate"]


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = ap.add_subparsers(dest="cmd", required=True)

    p = sub.add_parser("ffb", help="send force feedback")
    p.add_argument("hand", choices=["left", "right"])
    p.add_argument("curls", type=int, nargs=5, metavar="CURL", help="thumb index middle ring pinky, 0..1000")

    p = sub.add_parser("calibrate", help="start/stop pose calibration")
    p.add_argument("hand", choices=["left", "right"])
    p.add_argument("action", choices=["start", "stop"])

    p = sub.add_parser("input", help="send glove input (communication_protocol=2)")
    p.add_argument("hand", choices=["left", "right"])
    p.add_argument("--curl", type=float, help="fixed curl 0..1 for all fingers (default: animate)")
    p.add_argument("--splay", type=float, default=-2.0, help="splay 0..1, -2 = not provided (default)")
    p.add_argument("--joy", type=float, nargs=2, default=[0.0, 0.0], metavar=("X", "Y"), help="-1..1")
    p.add_argument("--buttons", default="", help="comma separated: " + ",".join(BUTTONS))
    p.add_argument("--rate", type=float, default=60.0)
    p.add_argument("--duration", type=float, default=0.0, help="seconds to stream (0 = send once)")

    p = sub.add_parser("discover", help="set the tracked device index the glove follows")
    p.add_argument("hand", choices=["left", "right"])
    p.add_argument("index", type=int)

    sub.add_parser("list", help="list endpoints the driver is listening on")

    args = ap.parse_args()

    if args.cmd == "list":
        eps = listening_endpoints()
        print("\n".join(eps) if eps else "no OpenGloves endpoints are listening (driver not loaded?)")
        return

    if args.cmd == "ffb":
        s = connect(PIPES["ffb"].format(hand=args.hand))
        s.sendall(struct.pack(FFB_FORMAT, *args.curls))
    elif args.cmd == "calibrate":
        s = connect(PIPES["calibrate"].format(hand=args.hand))
        s.sendall(struct.pack(CALIBRATE_FORMAT, 1 if args.action == "start" else 0))
    elif args.cmd == "discover":
        s = connect(PIPES["discover"].format(hand=args.hand))
        s.sendall(struct.pack(DISCOVER_FORMAT, args.index))
    elif args.cmd == "input":
        pressed = set(b for b in args.buttons.split(",") if b)
        unknown = pressed - set(BUTTONS)
        if unknown:
            sys.exit("unknown buttons: " + ",".join(sorted(unknown)))
        s = connect(PIPES["input_v2"].format(hand=args.hand))
        start = time.monotonic()
        while True:
            t = time.monotonic() - start
            if args.curl is not None:
                curls = [args.curl] * 5
            else:
                curls = [math.sin(t * 2 + i * 0.6) * 0.5 + 0.5 for i in range(5)]
            flexion = [c for c in curls for _ in range(4)]
            buttons = [b in pressed for b in BUTTONS]
            trigger = 1.0 if "trigger" in pressed else max(0.0, curls[1] * 2 - 1)
            s.sendall(struct.pack(INPUT_V2_FORMAT, *flexion, *([args.splay] * 5), *args.joy, *buttons, trigger))
            if t >= args.duration:
                break
            time.sleep(1.0 / args.rate)
    s.close()


if __name__ == "__main__":
    main()
