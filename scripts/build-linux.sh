#!/usr/bin/env bash
# Configure + build + test on Linux / WSL. Usage: scripts/build-linux.sh [preset]
set -euo pipefail
preset="${1:-linux}"
export VCPKG_ROOT="${VCPKG_ROOT:-$HOME/dev/vcpkg}"
export QT_ROOT="${QT_ROOT:-$HOME/Qt/6.11.3/gcc_64}"
cd "$(dirname "$0")/.."
cmake --preset "$preset"
cmake --build --preset "$preset"
ctest --preset linux
