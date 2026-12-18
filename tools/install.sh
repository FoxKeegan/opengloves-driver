#!/usr/bin/env bash
# Install / uninstall the OpenGloves SteamVR driver on Linux.
#
#   tools/install.sh              build (if needed), copy to ~/.local/share/opengloves/openglove, register with SteamVR
#   tools/install.sh --uninstall  unregister and remove
#   tools/install.sh --status     show whether SteamVR knows about the driver
#
# Restart SteamVR afterwards. Settings live in SteamVR's steamvr.vrsettings under "driver_openglove" etc.
# (edit them with the OpenGloves UI, or by hand while SteamVR is closed).
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
BUILD="${BUILD:-$ROOT/build}"
DEST="${OPENGLOVES_INSTALL_DIR:-${XDG_DATA_HOME:-$HOME/.local/share}/opengloves}/openglove"

find_steamvr() {
  local candidates=(
    "${STEAMVR_PATH:-}"
    "$HOME/.local/share/Steam/steamapps/common/SteamVR"
    "$HOME/.steam/steam/steamapps/common/SteamVR"
    "$HOME/.var/app/com.valvesoftware.Steam/.local/share/Steam/steamapps/common/SteamVR"
  )
  for c in "${candidates[@]}"; do
    [ -n "$c" ] && [ -x "$c/bin/vrpathreg.sh" ] && { echo "$c"; return 0; }
  done
  # SteamVR may live in another Steam library folder
  local vdf
  for vdf in "$HOME/.local/share/Steam/steamapps/libraryfolders.vdf" "$HOME/.steam/steam/steamapps/libraryfolders.vdf"; do
    [ -f "$vdf" ] || continue
    while read -r lib; do
      [ -x "$lib/steamapps/common/SteamVR/bin/vrpathreg.sh" ] && { echo "$lib/steamapps/common/SteamVR"; return 0; }
    done < <(sed -n 's/.*"path"[[:space:]]*"\(.*\)".*/\1/p' "$vdf")
  done
  return 1
}

vrpathreg() {
  "$STEAMVR/bin/vrpathreg.sh" "$@"
}

STEAMVR="$(find_steamvr)" || { echo "SteamVR not found. Install it from Steam, or set STEAMVR_PATH."; exit 1; }

case "${1:-install}" in
  --status|status)
    vrpathreg show | sed -n '/External Drivers/,$p'
    exit 0
    ;;
  --uninstall|uninstall)
    vrpathreg removedriver "$DEST" || true
    rm -rf "$DEST"
    echo "Removed $DEST and unregistered it from SteamVR. Restart SteamVR."
    exit 0
    ;;
  install|--install)
    ;;
  *)
    sed -n '2,10p' "$0"; exit 2
    ;;
esac

if [ ! -f "$BUILD/openglove/bin/linux64/driver_openglove.so" ]; then
  echo "Building..."
  cmake -S "$ROOT" -B "$BUILD" -DCMAKE_BUILD_TYPE=Release
  cmake --build "$BUILD" --parallel
fi

if pgrep -x vrserver >/dev/null; then
  echo "Note: SteamVR is running. The driver will load the next time SteamVR starts."
fi

# Remove any old copy of the driver registered from elsewhere (e.g. straight from a build folder)
while read -r path; do
  if [ -f "$path/driver.vrdrivermanifest" ] && grep -q '"name"[[:space:]]*:[[:space:]]*"openglove"' "$path/driver.vrdrivermanifest" && [ "$path" != "$DEST" ]; then
    echo "Unregistering other OpenGloves copy at $path"
    vrpathreg removedriver "$path" || true
  fi
done < <(vrpathreg show 2>/dev/null | sed -n 's/^[[:space:]]*\(openglove\)[[:space:]]*:[[:space:]]*//p')

mkdir -p "$(dirname "$DEST")"
rm -rf "$DEST.new"
cp -r "$BUILD/openglove" "$DEST.new"
rm -rf "$DEST"
mv "$DEST.new" "$DEST"

vrpathreg adddriver "$DEST"

echo
echo "Installed to $DEST"
echo "Registered with SteamVR at $STEAMVR"
echo
if ! id -nG | grep -qw dialout; then
  echo "WARNING: your user is not in the 'dialout' group, USB serial gloves won't be accessible:"
  echo "  sudo usermod -aG dialout $USER   (then log out and back in)"
fi
echo "Restart SteamVR to load the driver."
