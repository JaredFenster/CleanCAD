#!/usr/bin/env bash
# Run CleanCAD on Linux / WSL. Extra args go to cleancad (e.g. --api vulkan, --bench 600).
set -euo pipefail
export QT_ROOT="${QT_ROOT:-$HOME/Qt/6.11.3/gcc_64}"
# WSLg: prefer Wayland (no extra xcb packages needed).
if [[ -n "${WSL_DISTRO_NAME:-}" && -z "${QT_QPA_PLATFORM:-}" ]]; then export QT_QPA_PLATFORM=wayland; fi
exec "$HOME/build/cleancad${CLEANCAD_BUILD_SUFFIX:-}/${PRESET:-linux}/app/cleancad" "$@"
