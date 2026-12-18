#!/usr/bin/env bash
# Steam launch-option wrapper that runs opengloves_pipe_bridge.exe inside a Proton game's Wine session, so Windows
# mods that write to the OpenGloves named pipes (Boneworks/Bonelab force feedback, etc.) reach the Linux driver.
#
# In the game's Steam Properties -> Launch Options:
#     /full/path/to/opengloves-proton-wrapper.sh %command%
#
# EXPERIMENTAL: written without access to the games/mods. It starts the game, waits for its wineserver, then
# runs the bridge with the same Proton build and prefix so the pipes live in the game's Wine session.
# Log: ~/.local/state/opengloves-proton-bridge.log
set -u

HERE="$(cd "$(dirname "$(readlink -f "${BASH_SOURCE[0]}")")" && pwd)"
BRIDGE="$HERE/opengloves_pipe_bridge.exe"
LOG="${XDG_STATE_HOME:-$HOME/.local/state}/opengloves-proton-bridge.log"
mkdir -p "$(dirname "$LOG")"
exec 3>>"$LOG"
log() { echo "[$(date +%T)] $*" >&3; }

# Find the Proton script in the launch command (…/proton waitforexitandrun game.exe)
PROTON=""
for arg in "$@"; do
  case "$arg" in */proton) PROTON="$arg" ;; esac
done

if [ -z "$PROTON" ] || [ -z "${STEAM_COMPAT_DATA_PATH:-}" ] || [ ! -f "$BRIDGE" ]; then
  log "not a Proton launch, or bridge missing ($BRIDGE); starting the game without the bridge"
  exec "$@"
fi

PROTON_DIR="$(dirname "$PROTON")"
WINE=""
for cand in "$PROTON_DIR/files/bin/wine" "$PROTON_DIR/dist/bin/wine"; do
  [ -x "$cand" ] && { WINE="$cand"; break; }
done
export WINEPREFIX="$STEAM_COMPAT_DATA_PATH/pfx"

log "launch: proton=$PROTON prefix=$WINEPREFIX wine=${WINE:-none}"

"$@" &
GAME=$!

BRIDGE_PID=""
if [ -n "$WINE" ]; then
  (
    # wait until the game's wineserver is up, so the bridge joins the same Wine session
    for _ in $(seq 60); do
      pgrep -u "$USER" -f "wineserver" >/dev/null && break
      sleep 1
    done
    sleep 2
    log "starting bridge"
    WINEDEBUG=-all WINEDLLOVERRIDES="mscoree,mshtml=" exec "$WINE" "$BRIDGE"
  ) >&3 2>&1 &
  BRIDGE_PID=$!
else
  log "could not find Proton's wine binary in $PROTON_DIR; no bridge"
fi

wait "$GAME"
STATUS=$?
if [ -n "$BRIDGE_PID" ]; then
  pkill -P "$BRIDGE_PID" 2>/dev/null
  kill "$BRIDGE_PID" 2>/dev/null
  pkill -f "opengloves_pipe_bridge.exe" 2>/dev/null
fi
log "game exited ($STATUS)"
exit "$STATUS"
