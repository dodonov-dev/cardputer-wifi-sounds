#!/usr/bin/env bash
# Build and run the host tests for lib/scene (no PlatformIO, no board). Exit status is non-zero on any failure.
set -euo pipefail
cd "$(dirname "$0")/.."
out="${TMPDIR:-/tmp}/scene_test"
g++ -std=c++17 -O1 -Wall -Wextra -Werror -Iinclude -Ilib/scene lib/scene/Scene.cpp test/host/scene_test.cpp -o "$out" -lm
"$out"
