> **4.0.0:** a fordító C++-ban készül (`src/fordito/`), lásd `CLAUDE.md`. Az alábbi szöveg a 3.5-ös Rust-változaté.

# Aurela

Saját, natívra forduló programnyelv. Behúzás alapú szintaxis, statikus típusok
típuskikövetkeztetéssel, modulorientált felépítés. A fordító Rustban készül és
LLVM IR-t generál, amiből az `nxcc` hardverre hangolt fordító
(ha nincs telepítve: `clang`, az nxcc mintájára összeállított flag-ekkel) készít natív binárist.

```
module main
use io

fn fib(n: int) -> int
    if n < 2
        return n
    return fib(n - 1) + fib(n - 2)

fn main()
    n := 10
    io.print(fib(n))
```

**Kezdőknek:** [`docs/bevezeto.md`](docs/bevezeto.md) (vagy `aurela bevezeto`) – egy óra alatt
egy több modulból álló, tesztelt programig. A teljes nyelvleírás: [`docs/nyelv.md`](docs/nyelv.md)
(`aurela doksi`). Ami ebben a nyelvben készült: az **Aurela Linux** ([`aurela-linux/`](aurela-linux/README.md)).

## Előfeltételek
- Rust (cargo) – https://rustup.rs
- clang / LLVM (tesztelve: 22.1), SPIR-V backenddel a GPU-kódhoz; `ld.lld` a ThinLTO-hoz
- ajánlott: `nxcc` (tesztelve: 1.1.0) – ha a `PATH`-ban van, az Aurela automatikusan ezt használja
- GPU-hoz (opcionális): OpenCL 2.1+ meghajtó SPIR-V támogatással (pl. Mesa rusticl);
  nélküle a `gpu` modul a CPU-szálakon fut

## Telepítés
```
./telepit.sh               # telepítés / frissítés (sudo nélkül)
./telepit.sh --eltavolit   # eltávolítás
```
- az `aurela` parancs a `~/.cargo/bin` könyvtárba kerül (`cargo install`); a futtatókörnyezet és a
  nyelvi leírás a fordítóba van ágyazva, így bármelyik könyvtárból önállóan működik
- szintaxiskiemelés és szóközös behúzás `.aur` fájlokhoz: Kate, Sublime Text, vim, micro
  (a fájlok forrása: `editors/`)

## Használat
```
aurela uj projekt                    # új projekt (main.aur, README.md, .gitignore)
aurela run main.aur [argumentumok]   # fordítás és futtatás
aurela build main.aur -o program     # natív bináris
aurela build main.aur --profil size --hordozhato --vedett
aurela ir main.aur                   # a generált LLVM IR
aurela doksi                         # nyelvi leírás (lapozóval)
aurela --verzio                      # verzió + a natív háttér (nxcc / clang)
```

### Natív fordítás (2.0)
A `build` és a `run` (a forrásfájl előtt) ugyanazokat a kapcsolókat fogadja, az nxcc mintájára:

| kapcsoló | jelentés |
|---|---|
| `--profil safe` | `-O2` |
| `--profil max` | alap: `-O3`, a gép CPU-jára hangolva (`-march`), ThinLTO, `--gc-sections` |
| `--profil fast` | `max` + `-ffast-math` (a lebegőpontos eredmények eltérhetnek) |
| `--profil size` | `-Oz`, a lehető legkisebb (strippelt) bináris |
| `--profil debug` | `-O0`, hibakeresési adatok, AddressSanitizer + UBSan |
| `--hordozhato` | általános x86-64 szint a pontos CPU helyett – más gépen is fut |
| `--vedett[=max]` | visszafejtés elleni védelem (szimbólumok, metaadatok eltávolítása) |

Ha az `nxcc` telepítve van, az Aurela neki adja tovább ezeket (`--nx-profile`, `--nx-portable`,
`--nx-harden`); különben a `clang`-ot hívja a fenti flag-ekkel. A GPU-kód (SPIR-V) mindig `clang`-gal készül.

Környezeti változók: `AURELA_CC` (natív fordító; `nxcc*` nevű esetén nxcc-módban hívja),
`AURELA_PROFIL` (alapprofil), `AURELA_SZALAK` (szálak száma), `AURELA_GPU=0` (GPU kikapcsolása),
`AURELA_DEBUG_ARC=1` (szivárgásszámláló).

### Példák a repóból
```
aurela run examples/fib.aur
aurela run examples/modulok/main.aur # többmodulos példa
aurela run examples/adatok.aur       # rekordok, listák, értékszemantika
aurela run examples/fuggvenyek.aur   # lambdák, closure-ök, callbackek
aurela run examples/async.aur        # async/await, párhuzamos feladatok, időzítők
aurela run examples/hibakezeles.aur  # T!, try, else
aurela run examples/szotar.aur       # szótárak
aurela run examples/szabvany.aur     # stringek, listák, math
aurela run examples/gpu.aur          # GPU: map / reduce
aurela run examples/bitek.aur        # bit modul (CPU-n és GPU-kernelben)
aurela run examples/atiranyitas.aur  # 3.1: átirányítás, mint a bash-ban (> >> < 2>)
aurela run examples/elixir.aur       # 3.5: atomok (:ok), ennes-minta, when, cond, |> pipe
aurela run examples/hagyomanyos_async.aur  # 3.5: C++-szerű async(f, …), get / wait / wait_for

# parancssori program: bitfordító „titkosító” (kétszer futtatva visszaállít)
aurela build examples/bitfordito.aur -o bitfordito
./bitfordito titok.pdf titok.bin
```

## Felépítés
| fájl | feladat |
|---|---|
| `src/loader.rs` | modulok betöltése, `use` → fájl, körkörös import felismerése |
| `src/lexer.rs` | tokenizálás, behúzásból `INDENT`/`DEDENT` tokenek |
| `src/parser.rs` | rekurzív leszálló parser → AST (`src/ast.rs`) |
| `src/typeck.rs` | típusellenőrzés, névfeloldás → típusos AST (`src/tast.rs`) |
| `src/codegen.rs` | típusos AST → LLVM IR szöveg |
| `src/bitops.rs` | a `bit` modul műveletei LLVM IR-ként (közös a CPU- és a GPU-kódnak) |
| `src/gpu.rs` | GPU-kernelek: ellenőrzés és SPIR-V-re szánt LLVM IR |
| `src/driver.rs` | fordítási folyamat, profilok, nxcc / clang hívása (CPU-kód), clang (SPIR-V) |
| `runtime/` | futtatókörnyezet rétegenként: `mag.c` (atomi ARC, COW, stringek, listák, szótárak, kiírás), `async.c` (többszálú feladatütemező, időzítők), `io.c` (fájlok, külső programok), `gpu.c` (OpenCL); közös fejléc: `aurela_rt.h` |
| `src/main.rs` | parancssori felület |

Nyelvi leírás: [docs/nyelv.md](docs/nyelv.md). Tesztek: `cargo test`.

További parancsok (3.0): `aurela teszt [fájl | könyvtár]` a forrásban lévő `test "név"` blokkokat
futtatja; `aurela mer` a `meres/` mérőkészletét méri (`--osszevet meres/alap-2.0.txt` a 2.0-hoz
hasonlít); `aurela build --statikus` musl-lel szerkesztett statikus binárist készít.

## Ütemterv
1. ✅ Alapok – `int`, függvények, `if`/`while`, `io.print`, natív bináris
2. ✅ Típusellenőrző + kikövetkeztetés, `bool`/`float`/`string`, `:=` deklaráció
3. ✅ Modulrendszer: több fájl, `use`/`as`/`(nevek)`, `pub`, konstansok, privát modulállapot
4. ✅ Rekordok, listák, string-műveletek, pont-szintaxis; ARC + copy-on-write futtatókörnyezet (C)
5. ✅ Függvények értékként, lambdák (`x => ...`), záró blokk-lambda, érték szerinti closure, `map`/`filter`/`reduce`/`each`
6. ✅ `async fn` / `await` / `Task[T]`, többszálú ütemező (stackful coroutine-ok), atomi ARC, modulállapot-zár, `ido` / `fajl` / `io.sor`
7. ✅ `for` / `break` / `continue`, UTF-8 stringek, string- és listafüggvények, `math`, hibakezelés (`T!`, `try`, `else`), szótár (`{K: V}`)
8. ✅ GPU: `gpu.map` / `gpu.reduce` – a lambdából OpenCL-kernel (LLVM → SPIR-V), `Task`-kal; CPU-s visszaesés
9. ✅ `rendszer` modul: külső programok indítása (`indit` / `fut` / `leallit`), futtatása és kimenetük beolvasása (`futtat`, `kimenet`)
10. ✅ **2.0** – natív fordítás az `nxcc`-vel (vagy clang-gal az nxcc mintájára): profilok (`safe` / `max` / `fast` / `size` / `debug`), `--hordozhato`, `--vedett`
11. ✅ **3.1** – átirányítás a bash mintájára egy utasítás idejére: `kif > "f"` (felülír), `>>` (hozzáfűz), `< "f"` (bemenet), `2>` / `2>>` (hibakimenet); kifejezésben a `<` / `>` összehasonlítás marad
12. ✅ **3.5** – az Elixir mintájára: atom típus (`:ok`, a neve az értéke), ennes-minta és őrfeltétel (`when`) a `match`-ben, `cond`, `|>` pipe; hagyományos, C++-szerű aszinkron végrehajtás: `async(f, …)` / `async(:halasztott, f, …)` bármely függvénnyel, `t.get()` / `wait()` / `wait_for(ms)` / `kesz()` bármely függvényben
