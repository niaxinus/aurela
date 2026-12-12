#!/usr/bin/env bash
# A 3.0 kiadási feltétele: a 2.0-s programok azonos kimenettel futnak. A regressziós programokat
# a telepített 2.0-s fordítóval (~/.cargo/bin/aurela) és a fejlesztés alattival is lefordítja,
# lefuttatja ugyanazokkal az argumentumokkal (szabványos bemenet nélkül), és összeveti a
# kimenetet és a kilépési kódot.
#
#   regresszio/kimenet.sh [szűrő]
#
# A futások fajtái (a táblázat alább):
#   pontos    a kimenet bájtra azonos
#   maszkolt  a véletlen adatokkal dolgozó öntesztek: a számjegyeket maszkolva azonos
#   kereszt   a 2.0-s program titkosít, a 3.0-s visszafejt, és fordítva (a fájlformátum azonos)
# Hálózatot, rendszerállapotot módosító vagy interaktív futás nincs a listában.
set -uo pipefail
cd "$(dirname "$0")/.."
REGI="${AURELA_REGI:-$HOME/.cargo/bin/aurela}"
cargo build --release --quiet || exit 1
UJ="$PWD/target/release/aurela"
SZURO="${1:-}"
ki="$(mktemp -d)"
trap 'rm -rf "$ki"' EXIT
jo=0; rossz=0

# program → bináris (mindkét fordítóval, egyszer)
fordit() {
    local f="$1" n
    n="$(echo "$f" | tr / _)"
    if [[ ! -x "$ki/$n.2" ]]; then
        "$REGI" build "regresszio/$f/main.aur" -o "$ki/$n.2" >"$ki/naplo" 2>&1 || { echo "HIBA: $f nem fordul a 2.0-val"; return 1; }
        "$UJ" build "regresszio/$f/main.aur" -o "$ki/$n.3" >"$ki/naplo" 2>&1 || { echo "HIBA: $f nem fordul a 3.0-val"; return 1; }
    fi
    echo "$ki/$n"
}

eredmeny() {
    if [[ "$1" == ok ]]; then
        jo=$((jo + 1))
        echo "ok    $2"
    else
        rossz=$((rossz + 1))
        echo "HIBA  $2"
        [[ -n "${3:-}" ]] && sed 's/^/      /' <<<"$3" | head -12
    fi
}

futas() { # fajta program argumentumok...
    local fajta="$1" f="$2"
    shift 2
    local nev="$f $*"
    [[ -n "$SZURO" && "$nev" != *"$SZURO"* ]] && return
    local b
    b="$(fordit "$f")" || { eredmeny hiba "$nev"; return; }
    local munka="$ki/munka"
    rm -rf "$munka"; mkdir -p "$munka"
    (cd "$munka" && timeout 60 "$b.2" "$@" </dev/null >"$ki/ki.2" 2>&1; echo "kód: $?" >>"$ki/ki.2")
    rm -rf "$munka"; mkdir -p "$munka"
    (cd "$munka" && timeout 60 "$b.3" "$@" </dev/null >"$ki/ki.3" 2>&1; echo "kód: $?" >>"$ki/ki.3")
    if [[ "$fajta" == maszkolt ]]; then
        sed -i 's/[0-9]\+/N/g' "$ki/ki.2" "$ki/ki.3"
    fi
    if cmp -s "$ki/ki.2" "$ki/ki.3"; then
        eredmeny ok "$nev"
    else
        eredmeny hiba "$nev" "$(diff "$ki/ki.2" "$ki/ki.3")"
    fi
}

kereszt() { # program titkosít-parancs visszafejt-parancs [kapcsolók...]
    local f="$1" tit="$2" vissza="$3"
    shift 3
    local nev="$f $tit/$vissza (kereszt)"
    [[ -n "$SZURO" && "$nev" != *"$SZURO"* ]] && return
    local b
    b="$(fordit "$f")" || { eredmeny hiba "$nev"; return; }
    head -c 5000 /dev/urandom >"$ki/eredeti"
    printf 'Árvíztűrő tükörfúrógép\n' >>"$ki/eredeti"
    local hiba=""
    for par in "2 3" "3 2"; do
        set -- $par "$@"
        local a="$1" v="$2"
        shift 2
        rm -f "$ki/rejtett" "$ki/vissza"
        "$b.$a" "$tit" "$ki/eredeti" "$ki/rejtett" "$@" </dev/null >"$ki/naplo" 2>&1 || hiba+="$a.0 $tit: $(tail -2 "$ki/naplo")"$'\n'
        "$b.$v" "$vissza" "$ki/rejtett" "$ki/vissza" "$@" </dev/null >"$ki/naplo" 2>&1 || hiba+="$v.0 $vissza: $(tail -2 "$ki/naplo")"$'\n'
        cmp -s "$ki/eredeti" "$ki/vissza" || hiba+="$a.0 → $v.0: a visszafejtett fájl eltér"$'\n'
    done
    if [[ -z "$hiba" ]]; then eredmeny ok "$nev"; else eredmeny hiba "$nev" "$hiba"; fi
}

futas maszkolt 02-bitmanipulacios-titkositas-01 onteszt
futas maszkolt 06-titkositasok/01-bitkevero onteszt
futas maszkolt 06-titkositasok/02-bitkevero-2.0-as onteszt
futas maszkolt 06-titkositasok/03-jpeg onteszt
futas pontos 06-titkositasok/04-enigma onteszt
futas pontos 06-titkositasok/04-enigma gep HELLOAURELA
futas pontos 11-bitcoin/01-bitcoin-banyaszat onteszt
futas pontos 02-bitmanipulacios-titkositas-01 --help
futas pontos 08-eszperanto-tanito --verzio
futas pontos 08-eszperanto-tanito --sugo
futas pontos 09-spanyol-nyelvoktato --verzio
futas pontos 09-spanyol-nyelvoktato --sugo
futas pontos 07-nxbash --verzio
futas pontos 07-nxbash --parancsok
futas pontos 07-nxbash -c 'for i in 1 2 3; do echo "$i: $((i * i))"; done; x=aurela; echo "${#x} ${x^^} ${x:1:3}"; echo $(echo al)$(echo heja)'
futas pontos 07-nxbash -c 'f() { local a=$1; shift; echo "$a|$*|$#"; }; f egy ketto harom; [ 3 -gt 2 ] && echo igaz || echo hamis; case alma in a*) echo minta;; esac'
futas pontos 07-nxbash -c 'printf "%s-%d\n" a 1 b 2; echo $((7 / 2)) $((7 % 3)) $((2 ** 10)); false; echo $?'
futas pontos 10-rendszer-programozas/01-aurela-tuzfal --help
futas pontos 10-rendszer-programozas/01-aurela-tuzfal szimulal
futas pontos 10-rendszer-programozas/02-masik-ssd-re-portolas --help
kereszt 02-bitmanipulacios-titkositas-01 titkosit visszafejt -j proba-jelszo
kereszt 06-titkositasok/01-bitkevero titkosit visszafejt -j proba-jelszo
kereszt 06-titkositasok/02-bitkevero-2.0-as titkosit visszafejt -j proba-jelszo
kereszt 06-titkositasok/04-enigma titkosit visszafejt -j proba-jelszo

echo "egyezik: $jo, eltér: $rossz"
[[ $rossz -eq 0 ]]
