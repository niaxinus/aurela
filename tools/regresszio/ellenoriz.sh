#!/usr/bin/env bash
# Regressziós ellenőrzés: a meglévő 2.0-s Aurela-programok mindegyikének le kell fordulnia
# a fejlesztés alatt álló fordítóval. Minden `fn main()`-t tartalmazó .aur fájl belépési pont.
#
#   regresszio/ellenoriz.sh            a helyben épített fordítóval (target/release/aurela)
#   AURELA=aurela regresszio/ellenoriz.sh   a telepített fordítóval (összehasonlításhoz)
set -uo pipefail
cd "$(dirname "$0")/.."
AURELA="${AURELA:-target/release/aurela}"
if [[ "$AURELA" == target/* ]]; then
    cargo build --release --quiet || exit 1
    AURELA="$PWD/$AURELA"
fi
ki="$(mktemp -d)"
trap 'rm -rf "$ki"' EXIT
jo=0; rossz=0
while IFS= read -r f; do
    if "$AURELA" build "$f" -o "$ki/prog" >"$ki/naplo" 2>&1; then
        jo=$((jo + 1))
    else
        rossz=$((rossz + 1))
        echo "HIBA: $f"
        sed 's/^/    /' "$ki/naplo" | head -5
    fi
done < <(grep -rlE '^fn main\(\)' regresszio --include='*.aur' | sort)
echo "lefordult: $jo, hibás: $rossz"
[[ $rossz -eq 0 ]]
