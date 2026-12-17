#!/usr/bin/env bash
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
OUT_DIR="$SCRIPT_DIR/dist"
OUT_BIN="$OUT_DIR/BO-Profiler.exe"

if ! command -v x86_64-w64-mingw32-g++ >/dev/null 2>&1; then
  echo "[ERROR] x86_64-w64-mingw32-g++ tidak ditemukan."
  echo "Install dulu di Ubuntu dengan:"
  echo "  sudo apt update && sudo apt install -y g++-mingw-w64-x86-64"
  exit 1
fi

mkdir -p "$OUT_DIR"

echo "[BUILD] Cross-compiling BO-Profiler.exe (Win64 static standalone)..."
x86_64-w64-mingw32-g++ \
  -O2 -std=c++17 -Wall -Wextra \
  -D_WIN32_WINNT=0x0A00 \
  -static -static-libgcc -static-libstdc++ \
  "$SCRIPT_DIR/src/main.cpp" \
  -o "$OUT_BIN" \
  -lole32 -luuid -lpropsys -ladvapi32 -lksuser -lpthread

ls -lh "$OUT_BIN"
echo "[OK] Siap dijalankan di Windows 11: $OUT_BIN"
