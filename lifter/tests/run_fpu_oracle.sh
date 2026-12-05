#!/bin/sh
# run_fpu_oracle.sh: emits the FPU ops with gen_fpu_ops.py (FPU=gekko or v2) and runs oracle_fpu.c on them
# SPDX-License-Identifier: GPL-3.0-or-later
set -e
L=$(cd "$(dirname "$0")/.." && pwd)
FPU=${FPU:-gekko}
OPT=${OPT:--O2}
O=$L/out/v3/fpu_$FPU
mkdir -p "$O"
$WRAP python3 -B "$L/tests/gen_fpu_ops.py" --fpu "$FPU" "$O/fpu_ops.c"
$WRAP gcc $OPT -std=gnu11 -ffp-contract=off -fno-strict-aliasing -Wall \
  -I"$L/runtime" "$L/tests/oracle_fpu.c" "$O/fpu_ops.c" -lm -o "$O/oracle_fpu"
"$O/oracle_fpu"
