#!/bin/sh
# build_gblaunch.sh: cross-compiles gblaunch.exe with mingw-w64 (static, system DLLs only)
# SPDX-License-Identifier: GPL-3.0-or-later
set -e
D=$(cd "$(dirname "$0")" && pwd)
OUT=${OUT:-$D/build}
mkdir -p "$OUT"
# LOCK names a flock file when other builds share the machine.
run() { if [ -n "$LOCK" ]; then flock "$LOCK" nice -n 19 "$@"; else nice -n 19 "$@"; fi; }
run x86_64-w64-mingw32-windres -I"$D" -O coff -o "$OUT/gblaunch_res.o" "$D/gblaunch.rc"
run x86_64-w64-mingw32-gcc -O2 -Wall -Wextra -municode -mwindows -static -s \
    -o "$OUT/gblaunch.exe" "$D/gblaunch.c" "$D/lskin.c" "$D/discid.c" "$D/lcore.c" "$OUT/gblaunch_res.o" \
    -lcomdlg32 -lshell32 -lcomctl32 -luxtheme -ldwmapi -lgdiplus
echo "$OUT/gblaunch.exe"
