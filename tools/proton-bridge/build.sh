#!/usr/bin/env bash
# Builds opengloves_pipe_bridge.exe with MinGW (dnf install mingw64-gcc) or Zig (pip install ziglang).
set -euo pipefail
cd "$(dirname "$0")"
if command -v x86_64-w64-mingw32-gcc >/dev/null; then
  x86_64-w64-mingw32-gcc -O2 -o opengloves_pipe_bridge.exe opengloves_pipe_bridge.c -lws2_32
elif command -v zig >/dev/null; then
  zig cc -target x86_64-windows-gnu -O2 -o opengloves_pipe_bridge.exe opengloves_pipe_bridge.c -lws2_32
elif python3 -c 'import ziglang' 2>/dev/null; then
  python3 -m ziglang cc -target x86_64-windows-gnu -O2 -o opengloves_pipe_bridge.exe opengloves_pipe_bridge.c -lws2_32
else
  echo "need a Windows cross compiler: sudo dnf install mingw64-gcc   (or: pip install --user ziglang)"; exit 1
fi
rm -f opengloves_pipe_bridge.pdb
echo "built $(pwd)/opengloves_pipe_bridge.exe"
