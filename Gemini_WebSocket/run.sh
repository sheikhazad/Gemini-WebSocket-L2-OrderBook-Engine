#!/usr/bin/env bash

set -e

BUILD_DIR="build"

echo "----------------------------------------"
echo " Gemini Order Book — Build & Run"
echo "----------------------------------------"

# Create build directory
mkdir -p "$BUILD_DIR"
cd "$BUILD_DIR"

# Configure (only if needed OR first run)
if [ ! -f "CMakeCache.txt" ]; then
    echo "[INFO] Configuring project..."
    cmake ..
fi

# Build (portable across Linux/macOS)
echo "[INFO] Building..."
cmake --build . --parallel "$(nproc 2>/dev/null || sysctl -n hw.ncpu)"

echo "[INFO] Build complete."

echo
echo "----------------------------------------"
echo " Running application"
echo "----------------------------------------"
echo

./gemini_l2_orderbook