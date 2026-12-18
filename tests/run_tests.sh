#!/usr/bin/env bash
# End-to-end tests of the Linux driver without hardware or SteamVR.
#
# Each scenario starts emulated gloves on pseudo-terminals (tools/glove_emulator.py), loads the real
# driver_openglove.so into the mock vrserver (tests/mock_vrserver.cpp) and checks what comes out.
#
#   tests/run_tests.sh [build dir]     (default: build)
set -u

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
BUILD="${1:-$ROOT/build}"
DRIVER="$BUILD/openglove"
HOST="$BUILD/mock_vrserver"
EMU="$ROOT/tools/glove_emulator.py"
IPC="$ROOT/tools/opengloves_ipc.py"
WORK="$(mktemp -d -t opengloves-tests.XXXXXX)"
trap 'kill $(jobs -p) 2>/dev/null; rm -rf "$WORK"' EXIT

PASS=0
FAIL=0
pass() { echo "  ok   $1"; PASS=$((PASS + 1)); }
fail() { echo "  FAIL $1"; FAIL=$((FAIL + 1)); }
check() { # check <description> <file> <grep -E pattern>
  if grep -qE "$3" "$2"; then pass "$1"; else fail "$1"; echo "------ $2"; tail -30 "$2"; echo "------"; fi
}
check_not() {
  if grep -qE "$3" "$2"; then fail "$1"; grep -E "$3" "$2" | head -5; else pass "$1"; fi
}
emulator() { # emulator <name> <args...>   starts in background, waits for the pty
  local name="$1"; shift
  python3 -I "$EMU" --link "$WORK/$name" "$@" > "$WORK/$name.log" 2>&1 &
  for _ in $(seq 50); do [ -e "$WORK/$name" ] && return 0; sleep 0.05; done
  echo "emulator $name did not start"; cat "$WORK/$name.log"; return 1
}
host() { # host <log name> <args...>
  local name="$1"; shift
  timeout 60 "$HOST" "$DRIVER" "$@" > "$WORK/$name" 2>&1
}

[ -x "$HOST" ] || { echo "build first: cmake -S . -B build && cmake --build build"; exit 2; }

echo "== serial, alpha encoding, both hands, knuckles emulation"
emulator left --duration 12
emulator right --duration 12
( sleep 2.0; python3 -I "$IPC" ffb right 100 200 300 400 500; python3 -I "$IPC" ffb left 1000 0 1000 0 1000 ) &
host t1.log --seconds 4 --haptic-at 2.5 --expect-input \
  --set communication_serial.left_port="$WORK/left" --set communication_serial.right_port="$WORK/right"
RC=$?
wait %3 2>/dev/null
sleep 0.3
[ $RC -eq 0 ] && pass "both gloves produced skeleton + input updates" || fail "mock host exit code $RC"
check "left glove registered as knuckles" "$WORK/t1.log" "TrackedDeviceAdded serial=LHR-E217CD00"
check "right glove registered as knuckles" "$WORK/t1.log" "TrackedDeviceAdded serial=LHR-E217CD01"
check "force feedback reached right glove" "$WORK/right.log" "force feedback thumb..pinky = 100 200 300 400 500"
check "force feedback reached left glove" "$WORK/left.log" "force feedback thumb..pinky = 1000 0 1000 0 1000"
check "haptic event reached glove" "$WORK/right.log" "haptic freq=160.00 dur=0.25 amp=0.80"
check "buttons decoded" "$WORK/t1.log" "\[a/click\]"
check_not "no non-finite values" "$WORK/t1.log" "^!!"
kill %1 %2 2>/dev/null; wait 2>/dev/null

echo "== serial, legacy encoding"
emulator right --encoding legacy --duration 8
host t2.log --seconds 3 --expect-input --set driver_openglove.left_enabled=false \
  --set driver_openglove.encoding_protocol=0 --set communication_serial.right_port="$WORK/right"
[ $? -eq 0 ] && pass "legacy encoding input flows" || { fail "legacy encoding input flows"; tail -20 "$WORK/t2.log"; }
check "legacy encoding selected" "$WORK/t2.log" "Using legacy encoding"
kill %1 2>/dev/null; wait 2>/dev/null

echo "== lucidgloves device type (device_driver = 0)"
emulator right --duration 8
host t3.log --seconds 3 --expect-input --set driver_openglove.left_enabled=false \
  --set driver_openglove.device_driver=0 --set communication_serial.right_port="$WORK/right"
[ $? -eq 0 ] && pass "lucidgloves device input flows" || { fail "lucidgloves device input flows"; tail -20 "$WORK/t3.log"; }
check "registered as lucidgloves" "$WORK/t3.log" "serial=lucidgloves-right"
kill %1 2>/dev/null; wait 2>/dev/null

echo "== named pipe input (communication_protocol = 2)"
( sleep 1.0; python3 -I "$IPC" input right --duration 2 --buttons a,trigger ) > "$WORK/ipc-input.log" 2>&1 &
host t4.log --seconds 4 --expect-input --set driver_openglove.left_enabled=false --set driver_openglove.communication_protocol=2
[ $? -eq 0 ] && pass "input over @vrapplication/input/glove/v2/right" || { fail "input over named pipe"; tail -20 "$WORK/t4.log"; cat "$WORK/ipc-input.log"; }
check "a button from ipc input" "$WORK/t4.log" "\[a/click\]"
wait 2>/dev/null

echo "== pose calibration over ipc"
emulator right --duration 8
( sleep 1.0; python3 -I "$IPC" calibrate right start; sleep 0.5; python3 -I "$IPC" calibrate right stop ) &
host t5.log --seconds 3 --set driver_openglove.left_enabled=false --set communication_serial.right_port="$WORK/right" \
  --set pose_settings.controller_override=true --set pose_settings.controller_override_right=11
check "calibration started" "$WORK/t5.log" "Starting calibration via external application"
check "calibration completed" "$WORK/t5.log" "Stopping calibration via external application"
check "ui calibration saved new offsets" "$WORK/t5.log" "driver wrote pose_settings.right_x_offset_degrees"
check "pose follows tracked controller 11" "$WORK/t5.log" "poses=[0-9]+ \(valid\)"
kill %1 2>/dev/null; wait 2>/dev/null

echo "== hardware calibration button"
emulator right --duration 8 --calibrate-after 1
host t6.log --seconds 4 --set driver_openglove.left_enabled=false --set communication_serial.right_port="$WORK/right" \
  --set pose_settings.hardware_calibration_button_enabled=true --set pose_settings.controller_override=true \
  --set pose_settings.controller_override_right=11
check "hardware button ran calibration (new offsets saved)" "$WORK/t6.log" "driver wrote pose_settings.right_x_offset_position"
kill %1 2>/dev/null; wait 2>/dev/null

echo "== unplug and replug"
emulator right --duration 1.5
( sleep 3; python3 -I "$EMU" --link "$WORK/right" --duration 4 > "$WORK/right2.log" 2>&1 ) &
host t7.log --seconds 6 --set driver_openglove.left_enabled=false --set communication_serial.right_port="$WORK/right"
check "disconnect detected" "$WORK/t7.log" "Detected device error"
check "reconnected after replug" "$WORK/t7.log" "Successfully reconnected to device"
wait 2>/dev/null

echo "== settings change at runtime (switch port)"
emulator a --duration 10
emulator b --duration 10
host t8.log --seconds 5 --reload-at 2 --set driver_openglove.left_enabled=false \
  --set communication_serial.right_port="$WORK/a" --set-later communication_serial.right_port="$WORK/b"
check "settings change detected" "$WORK/t8.log" "affects: right hand"
check "connected to new port" "$WORK/t8.log" "Successfully connected to device \($WORK/b\)"
kill %1 %2 2>/dev/null; wait 2>/dev/null

echo "== settings change that keeps the same port (e.g. moving the hand) reconnects to it"
emulator right --duration 10
host t8b.log --seconds 6 --reload-at 2 --set driver_openglove.left_enabled=false \
  --set communication_serial.right_port="$WORK/right" --set-later pose_settings.right_y_offset_position=0.1
check "device components restarted" "$WORK/t8b.log" "Restarted device components successfully"
N=$(grep -c "Successfully connected to device ($WORK/right)" "$WORK/t8b.log")
[ "$N" -ge 2 ] && pass "reopened the same port after the restart" || fail "same port opened $N times (expected 2)"
check_not "no 'busy' error on reopen" "$WORK/t8b.log" "Device or resource busy"
kill %1 2>/dev/null; wait 2>/dev/null

# glove follows device 11 with no offset, so its palm is where the scripted controller is held
HANDOVER_ARGS=(--held-controller --set driver_openglove.left_enabled=false --set pose_settings.controller_override=true
  --set pose_settings.controller_override_right=11 --set pose_settings.right_x_offset_position=0
  --set pose_settings.right_y_offset_position=0 --set pose_settings.right_z_offset_position=0)

echo "== controller handover: a controller picked up with a closed hand takes the hand, put down gives it back"
echo fist > "$WORK/pose-control"
emulator right --duration 10 --poses --hand right --control "$WORK/pose-control"
host t8c.log --seconds 8 "${HANDOVER_ARGS[@]}" --set communication_serial.right_port="$WORK/right"
check "controller for the right hand found" "$WORK/t8c.log" "right controller found \(device 12"
check "glove gives up the hand when the controller is picked up" "$WORK/t8c.log" "picked up .*gives up the hand role"
check "glove drops its hand priority" "$WORK/t8c.log" "hand selection priority 2147483647 -> -1000"
check "glove reports disconnected while yielded" "$WORK/t8c.log" "LHR-E217CD01 reports disconnected"
check "glove takes the hand back when the controller is put down" "$WORK/t8c.log" "put down .*takes back the hand role"
N=$(grep -c "role changes so far" "$WORK/t8c.log")
[ "$N" -eq 2 ] && pass "exactly two role changes" || fail "$N role changes (expected 2)"
kill %1 2>/dev/null; wait 2>/dev/null

echo "== controller handover: an open hand at the controller doesn't take it"
echo open > "$WORK/pose-control"
emulator right --duration 10 --poses --hand right --control "$WORK/pose-control"
host t8d.log --seconds 7 "${HANDOVER_ARGS[@]}" --set communication_serial.right_port="$WORK/right"
check_not "no handover with an open hand" "$WORK/t8d.log" "gives up the hand role"
kill %1 2>/dev/null; wait 2>/dev/null

echo "== controller handover can be turned off"
echo fist > "$WORK/pose-control"
emulator right --duration 10 --poses --hand right --control "$WORK/pose-control"
host t8e.log --seconds 7 "${HANDOVER_ARGS[@]}" --set communication_serial.right_port="$WORK/right" --set pose_settings.controller_handover=false
check_not "no handover when turned off" "$WORK/t8e.log" "Controller handover"
kill %1 2>/dev/null; wait 2>/dev/null

echo "== missing port is reported once, not spammed"
host t9.log --seconds 3 --set driver_openglove.left_enabled=false --set communication_serial.right_port=/dev/does-not-exist
N=$(grep -c "No such file or directory" "$WORK/t9.log")
[ "$N" -eq 1 ] && pass "missing port logged once" || fail "missing port logged $N times"

echo "== bluetooth by address (no device: must fail cleanly and keep retrying)"
host t10.log --seconds 3 --set driver_openglove.left_enabled=false --set driver_openglove.communication_protocol=1 \
  --set communication_btserial.right_name=00:11:22:33:44:55
check "bluetooth manager selected" "$WORK/t10.log" "Using bluetooth serial communication"
check "clean shutdown with bluetooth" "$WORK/t10.log" "\[host\] done"

echo "== TCP gateway for Wine/Proton programs"
emulator right --duration 8
( sleep 1.5
  python3 -I - <<'PY'
import socket, struct
s = socket.create_connection(("127.0.0.1", 52062)); s.sendall(b"vrapplication/ffb/curl/right\n" + struct.pack("<5h", 7, 8, 9, 10, 11)); s.close()
s = socket.create_connection(("127.0.0.1", 52062)); s.sendall(b"GET / HTTP/1.1\r\n\r\n"); s.close()
PY
) &
host t11.log --seconds 4 --set driver_openglove.left_enabled=false --set communication_serial.right_port="$WORK/right"
sleep 0.3
check "gateway relayed force feedback" "$WORK/right.log" "force feedback thumb..pinky = 7 8 9 10 11"
check "gateway rejected non-OpenGloves request" "$WORK/t11.log" "rejected endpoint name"
kill %1 2>/dev/null; wait 2>/dev/null

BRIDGE="$ROOT/tools/proton-bridge/opengloves_pipe_bridge.exe"
if command -v wine >/dev/null && [ -f "$BRIDGE" ] && [ -n "${OPENGLOVES_TEST_WINE_CLIENT:-}" ]; then
  echo "== Wine named pipe bridge (client: $OPENGLOVES_TEST_WINE_CLIENT)"
  export WINEPREFIX="$WORK/wineprefix" WINEDEBUG=-all WINEDLLOVERRIDES="mscoree,mshtml="
  timeout 120 wineboot -i >/dev/null 2>&1
  emulator right --duration 14
  host t12.log --seconds 12 --set driver_openglove.left_enabled=false --set communication_serial.right_port="$WORK/right" &
  sleep 1; timeout 11 wine "$BRIDGE" > "$WORK/bridge.log" 2>&1 &
  sleep 3; timeout 8 wine "$OPENGLOVES_TEST_WINE_CLIENT" >/dev/null 2>&1
  wait %2 2>/dev/null; wineserver -k 2>/dev/null
  check "windows pipe client reached the glove through the bridge" "$WORK/right.log" "force feedback thumb..pinky = 111 222 333 444 555"
  kill %1 2>/dev/null; wait 2>/dev/null
else
  echo "== Wine named pipe bridge: skipped (needs wine, the built bridge and OPENGLOVES_TEST_WINE_CLIENT)"
fi

echo
echo "passed $PASS, failed $FAIL"
[ "$FAIL" -eq 0 ]
