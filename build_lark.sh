#!/usr/bin/env bash
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "$0")" && pwd)"
REPO_ROOT="$(cd "$SCRIPT_DIR/.." && pwd)"
TOOLCHAIN="$REPO_ROOT/linux/work/br/out/host/share/buildroot/toolchainfile.cmake"
BUILD_DIR="$SCRIPT_DIR/build-lark"
GAME_DIR="${1:-}"

if [ ! -f "$TOOLCHAIN" ]; then
    echo "Error: Buildroot toolchain file not found at $TOOLCHAIN" >&2
    exit 1
fi

if [ ! -f "$SCRIPT_DIR/gen/wrms/wrms.cmake" ] || [ ! -f "$SCRIPT_DIR/gen/play/play.cmake" ]; then
    if [ -z "$GAME_DIR" ]; then
        echo "Usage: $0 <path-to-worms-gog-dir>" >&2
        echo "  (gen/wrms and gen/play do not exist yet; pass the folder containing WORMS.GOG, BIN/ and DATA/)" >&2
        exit 1
    fi
    echo "==> Running tools/gen_all.py on $GAME_DIR ..."
    python3 "$SCRIPT_DIR/tools/gen_all.py" --game-dir "$GAME_DIR"
fi

echo "==> Configuring CMake for Lark FreeBird (ARM926EJ-S, 16 MiB guest RAM)..."
cmake -S "$SCRIPT_DIR" -B "$BUILD_DIR" \
    -DCMAKE_TOOLCHAIN_FILE="$TOOLCHAIN" \
    -DCMAKE_BUILD_TYPE=Release \
    -DWRM_MEM_MB=16

echo "==> Building worms_linux..."
cmake --build "$BUILD_DIR" --target worms_linux -j"$(nproc)"

echo "==> Done: $BUILD_DIR/worms_linux"
file "$BUILD_DIR/worms_linux"
