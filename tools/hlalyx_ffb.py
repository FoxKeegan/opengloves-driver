#!/usr/bin/env python3
"""
Half-Life: Alyx force feedback for OpenGloves on Linux.

Linux replacement for the Windows "OpenGloves - Half-Life: Alyx Force Feedback Integration" middleman
(LucidVR/opengloves-hl-alyx-integration). It works the same way:

  1. Install LucidVR/opengloves-half-life-alyx-scripts into the game (copy its `game` folder over the game's),
  2. add `-condebug` to Half-Life: Alyx's launch options, so the game writes game/hlvr/console.log,
  3. run this script (before or after starting the game). It follows console.log and forwards every
     "[OpenGlovesParse]{Right} (500, 500, 500, 500, 500)" line to the driver's force feedback socket.

Works with the native Linux build and with Proton (the log is written into the game folder either way).

    ./hlalyx_ffb.py                      # finds Half-Life: Alyx in your Steam libraries
    ./hlalyx_ffb.py --game-dir /path/to/Half-Life\\ Alyx
    ./hlalyx_ffb.py --invert-hands
"""
import argparse
import glob
import os
import re
import socket
import struct
import sys
import time

LINE_RE = re.compile(r"\[OpenGlovesParse\]\{(Left|Right)\}\s*\(([^)]*)\)")
FFB_FORMAT = "<5h"


def steam_library_dirs():
    roots = [
        os.path.expanduser("~/.local/share/Steam"),
        os.path.expanduser("~/.steam/steam"),
        os.path.expanduser("~/.var/app/com.valvesoftware.Steam/.local/share/Steam"),
    ]
    libs = []
    for root in roots:
        vdf = os.path.join(root, "steamapps", "libraryfolders.vdf")
        if os.path.isfile(vdf):
            with open(vdf, errors="replace") as f:
                libs += re.findall(r'"path"\s*"([^"]+)"', f.read())
        libs.append(root)
    seen, out = set(), []
    for lib in libs:
        real = os.path.realpath(lib)
        if real not in seen and os.path.isdir(real):
            seen.add(real)
            out.append(real)
    return out


def find_game_dir():
    for lib in steam_library_dirs():
        for cand in glob.glob(os.path.join(lib, "steamapps", "common", "Half-Life Alyx")):
            if os.path.isdir(os.path.join(cand, "game", "hlvr")):
                return cand
    return None


class FfbSocket:
    """Connection to @vrapplication/ffb/curl/<hand>, reconnected on demand (SteamVR may restart)."""

    def __init__(self, hand):
        self.name = "vrapplication/ffb/curl/" + hand
        self.sock = None

    def send(self, curls):
        payload = struct.pack(FFB_FORMAT, *curls)
        for _ in range(2):
            if self.sock is None:
                try:
                    s = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
                    s.connect("\0" + self.name)
                    self.sock = s
                except OSError:
                    return False
            try:
                self.sock.sendall(payload)
                return True
            except OSError:
                self.sock.close()
                self.sock = None
        return False


def follow(path, poll=0.01):
    """Yields lines appended to `path`, handling the file appearing later, being truncated or recreated."""
    f = None
    inode = None
    pending = ""
    announced_wait = False
    # a log that already exists belongs to an earlier session: skip it. One created later is read from the start.
    skip_existing = True
    while True:
        if f is None:
            try:
                f = open(path, "r", errors="replace")
                inode = os.fstat(f.fileno()).st_ino
                if skip_existing:
                    f.seek(0, os.SEEK_END)
                print("following %s" % path, flush=True)
                announced_wait = False
            except FileNotFoundError:
                skip_existing = False
                if not announced_wait:
                    print("waiting for %s (start the game with -condebug)" % path, flush=True)
                    announced_wait = True
                time.sleep(1)
                continue

        chunk = f.read()
        if chunk:
            pending += chunk
            *lines, pending = pending.split("\n")
            for line in lines:
                yield line
            continue

        try:
            st = os.stat(path)
            if st.st_ino != inode or st.st_size < f.tell():
                # game restarted and recreated / truncated the log
                skip_existing = False
                f.close()
                f = None
                pending = ""
                continue
        except FileNotFoundError:
            skip_existing = False
            f.close()
            f = None
            continue
        time.sleep(poll)


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--game-dir", help="Half-Life: Alyx install folder (default: search Steam libraries)")
    ap.add_argument("--log", help="console.log path (overrides --game-dir)")
    ap.add_argument("--invert-hands", action="store_true", help="swap left and right (as in the Windows middleman)")
    args = ap.parse_args()

    log = args.log
    if not log:
        game = args.game_dir or find_game_dir()
        if not game:
            sys.exit("Half-Life: Alyx not found in your Steam libraries, pass --game-dir")
        log = os.path.join(game, "game", "hlvr", "console.log")
        if not os.path.isfile(os.path.join(game, "game", "hlvr", "scripts", "vscripts", "opengloves.lua")):
            print("warning: opengloves.lua not found in the game folder; install LucidVR/opengloves-half-life-alyx-scripts", flush=True)

    sockets = {"left": FfbSocket("left"), "right": FfbSocket("right")}
    warned = set()
    try:
        for line in follow(log):
            m = LINE_RE.search(line)
            if not m:
                continue
            hand = m.group(1).lower()
            if args.invert_hands:
                hand = "left" if hand == "right" else "right"
            try:
                curls = [max(0, min(1000, int(v.strip()))) for v in m.group(2).split(",")]
            except ValueError:
                continue
            if len(curls) != 5:
                continue
            if sockets[hand].send(curls):
                print("%s force feedback %s" % (hand, curls), flush=True)
                warned.discard(hand)
            elif hand not in warned:
                print("could not reach the driver for the %s hand (SteamVR running, hand enabled?)" % hand, flush=True)
                warned.add(hand)
    except KeyboardInterrupt:
        pass


if __name__ == "__main__":
    main()
