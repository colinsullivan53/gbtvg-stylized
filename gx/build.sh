#!/bin/sh
# build.sh: compile the GX core self test. WRAP is an optional prefix for gcc (nice, a memory cap).
# SPDX-License-Identifier: GPL-3.0-or-later
set -e
cd "$(dirname "$0")"
mkdir -p out
FLAGS="-std=c11 -O2 -g -Wall -Wextra -Wno-unused-parameter"
CORE="gx_state.c gx_fifo.c gx_vtx.c gx_tex.c gx_tev.c"
$WRAP gcc $FLAGS -o out/gx_selftest gx_selftest.c $CORE -lm
echo built
