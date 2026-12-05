#!/bin/sh
# run_oracle_v3.sh: lifts the oracle and switch sets with ppc2c_v3.py into out/v3/oracle, builds both harnesses, runs them
# SPDX-License-Identifier: GPL-3.0-or-later
set -e
L=$(cd "$(dirname "$0")/.." && pwd)
DOL=${DOL:?set DOL to the path of main.dol}
O=$L/out/v3/oracle
OPT=${OPT:--O2}
$WRAP python3 -B "$L/ppc2c_v3.py" --dol "$DOL" --out "$O" --closure --comments --hooks /dev/null $LIFT_FLAGS \
  --funcs 80004000,8000429c,80004350,802fa418,802f0ff0,802f0e74,802f0f34,802f0f78,802f110c,802f114c,802f117c,802ecd6c,802ece90,802ece38,8013cecc,800194c4,800194d0,803766ac,803766d8,8037670c,803767d8,80376828,80376920,80376a4c,80376a80,80376acc,80376af4,80376b48,8037699c,8032314c,803914a0,8039414c,800f81f8
CC="$WRAP gcc $OPT $XCFLAGS -std=gnu11 -ffp-contract=off -fno-strict-aliasing -Wall -Wno-unused-label -Wno-unused-variable -I$L/runtime -I$O"
RT="$L/runtime/ppc_rt.c $L/runtime/ppc_rt_v3.c"
$CC "$L/tests/oracle.c" "$O"/lifted_*.c "$O/lookup.c" $RT -lm -o "$O/oracle"
$CC "$L/tests/oracle_switch.c" "$O"/lifted_*.c "$O/lookup.c" $RT -lm -o "$O/oracle_switch"
"$O/oracle" "$DOL"
"$O/oracle_switch" "$DOL"
