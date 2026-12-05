#!/bin/sh
# hook_test_v3.sh: lifts two functions with tests/hooks_test_v3.txt and links them with and without the mod's replacement
# SPDX-License-Identifier: GPL-3.0-or-later
set -e
L=$(cd "$(dirname "$0")/.." && pwd)
DOL=${DOL:?set DOL to the path of main.dol}
O=$L/out/v3/hook_test
$WRAP python3 -B "$L/ppc2c_v3.py" --dol "$DOL" --out "$O" --hooks "$L/tests/hooks_test_v3.txt" \
  --funcs 802fa418,8032314c
CC="$WRAP gcc -O2 -std=gnu11 -ffp-contract=off -fno-strict-aliasing -fno-ipa-icf -Wall -Wno-unused-label -I$L/runtime -I$O"
$CC -c "$O/lifted_000.c" -o "$O/lifted_000.o"
$CC -c "$O/lookup.c" -o "$O/lookup.o"
$CC -c "$L/runtime/ppc_rt.c" -o "$O/ppc_rt.o"
$CC -c "$L/runtime/ppc_rt_v3.c" -o "$O/ppc_rt_v3.o"
ar rcs "$O/liblifted.a" "$O/lifted_000.o" "$O/lookup.o" "$O/ppc_rt.o" "$O/ppc_rt_v3.o"
$CC "$L/tests/hook_test_v3.c" "$L/tests/hook_mod_v3.c" "$O/liblifted.a" -lm -o "$O/hook_plain"
$CC -DWITH_REPLACE "$L/tests/hook_test_v3.c" "$L/tests/hook_mod_v3.c" "$O/liblifted.a" -lm -o "$O/hook_mod"
echo "-- without the replacement (weak lifted strlen)"; "$O/hook_plain" "$DOL"
echo "-- with the mod's strong fn_802fa418"; "$O/hook_mod" "$DOL"
