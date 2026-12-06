#!/bin/sh
# hashgate.sh REF_BIN REF_ROOT NEW_BIN NEW_ROOT TAG [T]: one deterministic gameplay.txt run of each build at the same time, then the hash compare
# SPDX-License-Identifier: GPL-3.0-or-later
R=$(cd "$(dirname "$0")/.." && pwd)
M=${OUT:-$PWD}/hashgate
T=${6:-900}
i=0
for pair in "$1|$2" "$3|$4"; do
  i=$((i + 1))
  BIN=${pair%%|*}; ROOT=${pair#*|}
  D=$M/$5$i; mkdir -p $D/saves; cp "$BIN" $D/gbwii
  printf '[graphics]\nscale = 1\nwidescreen = 1\nws_hud = 1\nfps_cap = 30\n' > $D/gbwii.ini
  (cd $D && env GBWII_NAND_ROOT=$D/saves timeout $T $WRAP ./gbwii --root "$ROOT" \
     --deterministic --speed 2 --det-hash $D/h.bin --bindings $R/tests/bindings_abs.txt --input-script $R/tests/gameplay.txt > run.log 2>&1; echo "exit $?" >> run.log) &
done
wait
python3 -B $R/tools/mp_hashcmp.py $M/${5}1/h.bin $M/${5}2/h.bin
grep -a "FATAL\|fatal\|exit " $M/${5}1/run.log $M/${5}2/run.log | head
