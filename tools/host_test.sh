#!/usr/bin/env bash
# Build and run the host tests for lib/scene and the menu model (no PlatformIO, no board). Exit status is non-zero on
# any failure.
set -euo pipefail
cd "$(dirname "$0")/.."
out="${TMPDIR:-/tmp}"
flags=(-std=c++17 -O1 -Wall -Wextra -Werror)
g++ "${flags[@]}" -Iinclude -Ilib/scene lib/scene/Scene.cpp test/host/scene_test.cpp -o "$out/scene_test" -lm
g++ "${flags[@]}" -Isrc src/Menu.cpp test/host/menu_test.cpp -o "$out/menu_test"
"$out/scene_test"
"$out/menu_test"
