# OpenGloves on Linux

This branch (`linux`, based on Release v0.5.2) builds the OpenGloves SteamVR driver natively for Linux, with the
same features as the Windows release. The Windows build is unchanged: platform code lives in `*_Win.*` / `*_Linux.*`
files and CMake picks the right set.

## Build

Needs CMake ≥ 3.16, a C++20 compiler, and optionally the D-Bus headers (Bluetooth lookup by name).

```sh
# Fedora / Nobara
sudo dnf install cmake gcc-c++ ninja-build dbus-devel libstdc++-static   # libstdc++-static is optional but recommended
git submodule update --init
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build
```

The driver folder is created at `build/openglove/` (`bin/linux64/driver_openglove.so`, the overlay helper,
`libopenvr_api.so` for the helper, and `resources/`).

## Install

```sh
tools/install.sh            # copies to ~/.local/share/opengloves/openglove and runs SteamVR's vrpathreg adddriver
tools/install.sh --status   # list the external drivers SteamVR knows about
tools/install.sh --uninstall
```

Restart SteamVR afterwards. **Note:** with default settings the driver adds two emulated Index (Knuckles)
controllers as soon as it loads, even with no gloves connected, exactly like on Windows. Disable a hand with
`driver_openglove.left_enabled/right_enabled` if you don't have it.

USB serial gloves need your user in the `dialout` group (`sudo usermod -aG dialout $USER`, then log in again).

## Settings

Same keys as on Windows (`steamvr.vrsettings`, sections `driver_openglove`, `communication_serial`, ...). The
OpenGloves UI edits them; see the `opengloves-ui-linux` repo (`linux/build.sh`). Linux-specific values:

| Setting | Linux value |
|---|---|
| `communication_serial.left_port` / `right_port` | a device path. Defaults `/dev/ttyUSB0` / `/dev/ttyUSB1`. Boards with native USB show up as `/dev/ttyACM0`. Prefer the stable names in `/dev/serial/by-id/`, because ttyUSB numbers change with plug order. |
| `communication_serial.baud_rate` | any rate; non-standard rates use `termios2` |
| `communication_btserial.left_name` / `right_name` | the glove's Bluetooth name as BlueZ shows it, **or** its address `AA:BB:CC:DD:EE:FF` |
| `communication_btserial.rfcomm_channel` | new, Linux only. `0` (default) tries channel 1, then 2–30. ESP32 `BluetoothSerial` uses 1. |

Bluetooth gloves must be paired first (desktop Bluetooth settings or `bluetoothctl pair <address>`), same as on Windows.
`build/opengloves_bt_list` lists what BlueZ knows, using the driver's own lookup code.

## How the Windows-only parts were replaced

| Windows | Linux |
|---|---|
| Win32 COM port (`CreateFile`, `SetCommState`, `WaitCommEvent`) | termios, raw 8N1, `poll()`; exclusive (`TIOCEXCL`); DTR asserted like `DTR_CONTROL_ENABLE` |
| Winsock RFCOMM + `BluetoothFindFirstDevice` | BlueZ RFCOMM kernel socket; name→address through BlueZ's D-Bus `GetManagedObjects` (libdbus loaded with `dlopen`, no build or runtime dependency on bluez-libs) |
| Named pipes `\\.\pipe\vrapplication\...` | abstract unix sockets with the same names, `@vrapplication/...`, carrying the same binary structs |
| `openglove_overlay.exe` + `CreateProcess` | `openglove_overlay` started by double fork (no zombies), `$ORIGIN` rpath for libopenvr_api |
| `GetModuleFileName` driver path | `dladdr` |

SteamVR on Linux runs `vrserver` inside the Steam Linux Runtime (pressure-vessel) container. That's why:
- the IPC uses *abstract* sockets: they have no filesystem path, and the container shares the host network namespace
- the driver exports only `HmdDriverFactory` and can statically link libstdc++ (when `libstdc++-static` is installed),
  so it doesn't depend on the container's C++ runtime or clash with other drivers' symbols
- nothing in the driver shells out to host tools

### IPC endpoints (for apps and mods)

| Endpoint | Struct | Purpose |
|---|---|---|
| `@vrapplication/ffb/curl/{left,right}` | 5 × int16 (thumb..pinky, 0–1000) | force feedback |
| `@vrapplication/functions/autocalibrate/{left,right}` | uint8 (1 start, 0 stop) | pose calibration |
| `@vrapplication/input/glove/v1|v2/{left,right}` | `VRInputDataVersion::v1` (116 B) / `v2` (120 B) | input when `communication_protocol = 2` |
| `@vrapplication/discovery/{left,right}` | int16 device index | which tracked device the glove follows (the overlay sends this) |

Each connection may send any number of fixed-size messages. `tools/opengloves_ipc.py` is a reference client:

```sh
tools/opengloves_ipc.py list
tools/opengloves_ipc.py ffb right 1000 1000 1000 1000 1000
tools/opengloves_ipc.py calibrate right start   # ... then: calibrate right stop
```

## Games

- **Half-Life: Alyx** (native or Proton): install `LucidVR/opengloves-half-life-alyx-scripts` into the game, add
  `-condebug` to its launch options, and run `tools/hlalyx_ffb.py`. It replaces the Windows "middleman" DLC.
- **Windows mods under Proton** (Boneworks/Bonelab force feedback, anything else that writes to the named pipes):
  the driver also listens on `127.0.0.1:52062` (`OPENGLOVES_TCP_PORT`, `0` disables). It accepts a line with the
  endpoint name, then raw bytes, and relays them to the socket. `tools/proton-bridge/opengloves_pipe_bridge.exe`
  hosts the real named pipes inside the game's Wine session and forwards to it. Use the launch-option wrapper:
  `/path/to/tools/proton-bridge/opengloves-proton-wrapper.sh %command%`. Build the exe with
  `tools/proton-bridge/build.sh`. *Experimental: the bridge is tested under plain Wine, but the wrapper hasn't
  been tried with a real Proton game.*

## Testing without hardware

```sh
tests/run_tests.sh
```

- `tools/glove_emulator.py` creates a pseudo-terminal that streams the firmware's exact packet format and prints the
  force feedback / haptics the driver sends back. Point `right_port` at it to try the driver in real SteamVR with
  no gloves: `tools/glove_emulator.py --link /tmp/lucidgloves-right`
- `build/mock_vrserver` loads `driver_openglove.so` the way vrserver does, implements the OpenVR driver interfaces,
  and records every input, pose and setting write.
- The scenarios cover: serial (alpha and legacy encodings), both device types, named-pipe input, UI and hardware
  calibration, unplug/replug, runtime settings changes, the Bluetooth failure path, the TCP gateway, and
  (`OPENGLOVES_TEST_WINE_CLIENT=...`) a Windows pipe client under Wine.

## Picking up your controllers while wearing the gloves

New in this port, on Windows too: pick up a controller with a glove on and that controller gets the hand; put it
down and the glove takes the hand back. The idea and its timings come from UmeFrame's hand tracking driver (MIT).

- **Picked up:** the glove's palm is within `controller_handover_radius` (default 0.15 m) of that hand's controller,
  with middle, ring and pinky curled at least `controller_handover_grip_curl` (default 0.4). An open hand brushing past
  doesn't count. If the glove's own pose is unknown, a moving controller counts as picked up.
- **Put down:** the controller lies still (within 2 mm and 1 degree for 0.4 s) and the hand is seen away from it for
  0.3 s. A controller held still while aiming stays in the hand, and a controller that briefly loses tracking is ignored.
- **The controller for a hand:** another driver's device of class Controller with that hand's role hint, or "left"/
  "right" in its name. The device the glove follows is never a candidate, and neither is UmeFrame's hand
  (`FHT-HAND*`).
- **How:** the glove drops its hand selection priority and reports itself disconnected, which is the only way to make
  SteamVR re-pick the device for a hand. Every handover makes SteamVR reload every app's input bindings, and it
  breaks after ~180 of them until restarted, so the detection is deliberately sticky. The log counts role changes.
- **Turning it off:** set `"controller_handover": false` in `pose_settings`.

## Tested in real SteamVR (Nobara, SteamVR 2.19.7, inside the sniper runtime)

With an emulated right glove (`tools/glove_emulator.py`) and the driver installed through `tools/install.sh`:
- the driver loads inside the container and registers the glove (`LucidVR` / `knuckles`, right-hand role)
- it connects to the serial port, and force feedback sent with `tools/opengloves_ipc.py` reaches the glove
- the overlay helper connects (after one refused attempt during SteamVR start-up, which is why it retries) and
  reports the controller to follow; with `controller_override` the glove pose is valid and follows that device
- saving settings from the UI sidecar reloads the driver live
- shutdown is clean (devices deactivate, the overlay exits, `vrserver` exits gracefully)

In VRChat (Steam Frame over Steam Link, emulated gloves following the headset): both hands follow every finger pose on
the avatar, the gloves drive VRChat's Index controller bindings, and picking up a Frame controller with a glove on hands
it the hand and gives it back when put down.

Interaction note: other hand-tracking drivers (e.g. frame-hand-tracking's `fht`) may report a hand role hint, so the
overlay can pick a tracked hand rather than a controller to follow. Use `controller_override` to choose explicitly.

## Not verified (no hardware here)

- Real gloves over USB serial. The termios path is exercised through a pty, which behaves like a CDC-ACM/USB-UART
  port except for real-world baud and DTR-reset timing.
- Real Bluetooth gloves. BlueZ name lookup works against a real BlueZ, but RFCOMM connect/stream is untested.
- The Proton launch wrapper with a real game.
