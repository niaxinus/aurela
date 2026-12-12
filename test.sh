#!/bin/sh
# Teszt: nyelvi jellemzők (1 és több szálon) + differenciális IR-összevetés a 3.5.0 (Rust) referenciával
# (példák, mérők, regresszió, jellemző- és hibaüzenet-tesztek, aurela-linux: bájtra azonos kimenet kell).
cd "$(dirname "$0")" || exit 1
A=${AURELA:-build/aurela}
AURELA_SZALAK=1 "$A" teszt tests/jellemzok || exit 1
"$A" teszt tests/jellemzok || exit 1
python3 -I tools/ir_osszevet.py $(find examples tools/meres tools/regresszio tests/jellemzok tests/hibak aurela-linux -name '*.aur' | sort) | tail -20 | tee /tmp/aurela-ir.txt
tail -1 /tmp/aurela-ir.txt | grep -q ' diff 0$' || exit 1
tools/regresszio/ellenoriz.sh
