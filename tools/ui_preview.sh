#!/usr/bin/env bash
# Render the UI on the host, with the real drawing code and M5GFX, into PNGs (no board needed).
# Usage: tools/ui_preview.sh [OUT_DIR]   (default: $TMPDIR/ui_preview; sheet.png shows every screen)
# Needs the PlatformIO library checkout (.pio/libdeps, created by the first `pio run`).
set -euo pipefail
cd "$(dirname "$0")/.."
G=.pio/libdeps/cardputer_adv/M5GFX
[ -d "$G/src" ] || { echo "ui_preview.sh: $G not found, run 'pio run' once" >&2; exit 1; }
build="${TMPDIR:-/tmp}/ui_preview_build"
out="${1:-${TMPDIR:-/tmp}/ui_preview}"
mkdir -p "$build/obj" "$out"
# LGFX_LINUX_FB picks M5GFX's Linux framebuffer back end, the one that builds without SDL. Only sprites are used.
flags=(-O1 -DLGFX_LINUX_FB -isystem "$G/src")
lib="$build/libm5gfx.a"
if [ ! -f "$lib" ] || [ "$G/library.json" -nt "$lib" ]; then  # the graphics library: built once per M5GFX version
    rm -f "$build"/obj/*.o
    for f in "$G"/src/lgfx/v1/*.cpp "$G"/src/lgfx/utility/*.c "$G"/src/lgfx/Fonts/*/*.c; do
        case "$f" in *.c) cc=(gcc) ;; *) cc=(g++ -std=c++17) ;; esac
        "${cc[@]}" "${flags[@]}" -w -c "$f" -o "$build/obj/$(basename "$f").o" &
    done
    wait
    ar rcs "$lib" "$build"/obj/*.o
fi
g++ -std=c++17 "${flags[@]}" -Wall -Wextra -Iinclude -Ilib/scene -Isrc \
    src/Ui.cpp src/Menu.cpp test/host/ui_preview.cpp "$lib" -o "$build/ui_preview"
"$build/ui_preview" "$out"
