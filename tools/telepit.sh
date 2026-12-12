#!/usr/bin/env bash
# Az Aurela fordító és a szerkesztő-kiegészítők telepítése (sudo nélkül, a felhasználónak).
#
#   ./telepit.sh               telepítés / frissítés
#   ./telepit.sh --eltavolit   eltávolítás
#
# Mit csinál:
#   - cargo install: az `aurela` parancs a ~/.cargo/bin könyvtárba kerül
#     (a futtatókörnyezet és a nyelvi leírás a fordítóba van ágyazva)
#   - szintaxiskiemelés: Kate, Sublime Text, vim, micro (.aur fájlok, szóközös behúzás)
set -euo pipefail
cd "$(dirname "$0")"

KATE_DIR="$HOME/.local/share/org.kde.syntax-highlighting/syntax"
SUBLIME_DIR="$HOME/.config/sublime-text/Packages/User"
VIM_DIR="$HOME/.vim"
MICRO_DIR="$HOME/.config/micro"

zold() { printf '\033[32m%s\033[0m\n' "$*"; }
sarga() { printf '\033[33m%s\033[0m\n' "$*"; }

# micro: szóközös behúzás az aurela fájltípusra (settings.json, a többi beállítás megmarad)
micro_beallitas() {
    local muvelet="$1" fajl="$MICRO_DIR/settings.json"
    python3 - "$fajl" "$muvelet" <<'PY'
import json, os, sys
path, op = sys.argv[1], sys.argv[2]
data = {}
if os.path.exists(path):
    with open(path) as f:
        text = f.read().strip()
        data = json.loads(text) if text else {}
if op == "be":
    data["ft:aurela"] = {"tabstospaces": True, "tabsize": 4}
else:
    data.pop("ft:aurela", None)
with open(path, "w") as f:
    json.dump(data, f, indent=4, ensure_ascii=False)
    f.write("\n")
PY
}

if [[ "${1:-}" == "--eltavolit" ]]; then
    cargo uninstall aurela 2>/dev/null && zold "aurela parancs eltávolítva" || sarga "az aurela parancs nem volt telepítve"
    rm -f "$KATE_DIR/aurela.xml"
    rm -f "$SUBLIME_DIR/Aurela.sublime-syntax" "$SUBLIME_DIR/Aurela.sublime-settings" "$SUBLIME_DIR/Aurela Comments.tmPreferences"
    rm -f "$VIM_DIR/syntax/aurela.vim" "$VIM_DIR/ftdetect/aurela.vim" "$VIM_DIR/ftplugin/aurela.vim"
    rm -f "$MICRO_DIR/syntax/aurela.yaml"
    [[ -f "$MICRO_DIR/settings.json" ]] && micro_beallitas ki
    zold "szerkesztő-kiegészítők eltávolítva"
    exit 0
fi

# előfeltételek
command -v cargo >/dev/null || { echo "hiba: nincs cargo (Rust): https://rustup.rs" >&2; exit 1; }
command -v clang >/dev/null || { echo "hiba: nincs clang – az Aurela az LLVM-re épül (a GPU-kódhoz is)" >&2; exit 1; }
if [[ -n "${AURELA_CC:-}" ]]; then
    command -v "$AURELA_CC" >/dev/null || { echo "hiba: nincs '$AURELA_CC' (AURELA_CC)" >&2; exit 1; }
elif command -v nxcc >/dev/null; then
    zold "natív háttér: nxcc ($(command -v nxcc))"
else
    sarga "natív háttér: clang (az nxcc nincs a PATH-ban – telepítve hardverre hangoltabb a kód)"
fi

echo "== aurela fordító (cargo install)"
cargo install --path . --locked --force --quiet
zold "telepítve: $(command -v aurela 2>/dev/null || echo "$HOME/.cargo/bin/aurela")"

echo "== szintaxiskiemelés"
mkdir -p "$KATE_DIR"
cp editors/kate/aurela.xml "$KATE_DIR/"
zold "Kate:    $KATE_DIR/aurela.xml"

if [[ -d "$HOME/.config/sublime-text" ]]; then
    mkdir -p "$SUBLIME_DIR"
    cp editors/sublime/Aurela.sublime-syntax editors/sublime/Aurela.sublime-settings \
       "editors/sublime/Aurela Comments.tmPreferences" "$SUBLIME_DIR/"
    zold "Sublime: $SUBLIME_DIR/Aurela.*"
else
    sarga "Sublime: kihagyva (nincs ~/.config/sublime-text)"
fi

mkdir -p "$VIM_DIR/syntax" "$VIM_DIR/ftdetect" "$VIM_DIR/ftplugin"
cp editors/vim/syntax/aurela.vim "$VIM_DIR/syntax/"
cp editors/vim/ftdetect/aurela.vim "$VIM_DIR/ftdetect/"
cp editors/vim/ftplugin/aurela.vim "$VIM_DIR/ftplugin/"
zold "vim:     $VIM_DIR/{syntax,ftdetect,ftplugin}/aurela.vim"

mkdir -p "$MICRO_DIR/syntax"
cp editors/micro/aurela.yaml "$MICRO_DIR/syntax/"
micro_beallitas be
zold "micro:   $MICRO_DIR/syntax/aurela.yaml (+ szóközös behúzás a settings.json-ban)"

echo
if ! command -v aurela >/dev/null; then
    sarga "Megjegyzés: a ~/.cargo/bin nincs a PATH-ban ebben a shellben; új terminálban már elérhető lesz."
fi
echo "Kész. Próba:  aurela uj proba && cd proba && aurela run main.aur"
