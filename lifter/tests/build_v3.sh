#!/bin/sh
# build_v3.sh: compiles a v3 output dir one chunk at a time, archives it, checks for .localalias and runs dispatch_check
# SPDX-License-Identifier: GPL-3.0-or-later
L=$(cd "$(dirname "$0")/.." && pwd)
O=$1
OPT=${OPT:--O2}
PIC=${PIC--fPIC}
B=$O/build$OPT
mkdir -p "$B"
# -fno-ipa-icf: gcc must not fold fn_ bodies into .localalias symbols, or a call through one skips an override.
CC="$WRAP gcc $OPT $PIC -fno-ipa-icf -std=gnu11 -ffp-contract=off -fno-strict-aliasing -w -I$L/runtime -I$O"
ok=0; bad=0; t0=$(date +%s)
for c in "$O"/lifted_*.c "$O/lookup.c" "$L/runtime/ppc_rt.c" "$L/runtime/ppc_rt_v3.c"; do
  n=$(basename "$c" .c)
  if $CC -c "$c" -o "$B/$n.o" 2>"$B/$n.err"; then ok=$((ok + 1)); else bad=$((bad + 1)); echo "FAILED $c"; head -5 "$B/$n.err"; fi
done
t1=$(date +%s)
rm -f "$B/libgbrecomp.a"
ar rcs "$B/libgbrecomp.a" "$B"/lifted_*.o "$B/lookup.o" "$B/ppc_rt.o" "$B/ppc_rt_v3.o"
$CC "$L/tests/dispatch_check.c" "$B/libgbrecomp.a" -lm -o "$B/dispatch_check" && link=ok || link=failed
t2=$(date +%s)
echo "opt $OPT $PIC -fno-ipa-icf: chunks compiled $ok, failed $bad, compile $((t1 - t0)) s, archive+link $((t2 - t1)) s, link $link"
echo "localalias symbols in $(ls "$B"/*.o | wc -l) objects: $(nm "$B"/*.o | grep -c localalias)"
echo "weak fn_ symbols: $(nm "$B"/lifted_*.o | grep -c ' W fn_')"
ls -l "$B/libgbrecomp.a" "$B/dispatch_check" | awk '{print $5, $9}'
"$B/dispatch_check" "$L/data/functions.tsv" "$L/data/jumptables.tsv" "$L/data/pointers_to_code.tsv"
