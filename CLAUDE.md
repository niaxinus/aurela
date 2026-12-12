# Aurela 4.0.0 – a fordító C++-ban (2026-12-11)

**Állapot:** a 3.5.0 (Cargo: 3.6.0) Rust-fordító teljes másolata + az elrendezés átállítva; a C++ port (`src/fordito/`)
részben készült: kész az `error`, `token`, `ast`, `box`, `utf8`, `lexer`, `bitops`, `parser`, `loader`, `fuggoseg`, `proc`, `tast`, `kepesseg`, `gpu` (ellenőrző + SPIR-V-IR kibocsátó: `gpu_emit.cpp`, a `gpu.ll` bájtra egyezik), `codegen` (CPU-rész: a `tests/egyseg/codegen_teszt.cpp` IR-je bájtra egyezik a 3.5-ös `ir` kimenetével: 36/36 példa, aurela-linux és regressziós belépő, GPU- / BPF-táblás nélkül), `typeck` (g++ tisztán fordul; `tests/egyseg/lexer_teszt.cpp` zöld; `tests/egyseg/parser_teszt.cpp`: mind a 282 érvényes .aur lefut, a 18 szintaktikai hibaüzenet egyezik a `tests/hibak`-kal). `tests/egyseg/loader_teszt.cpp`: mind a 19 betöltési/szintaktikai hibaüzenet bájtra egyezik a 3.5-ös fordítóéval. `tests/egyseg/typeck_teszt.cpp`: mind a 193 `tests/hibak` üzenet bájtra egyezik a 3.5-ös fordítóéval, a 40 jellemzőteszt, 18 példa és a regresszió / aurela-linux main.aur-jai hibátlanul átmennek. `bpf` (`bpf.cpp`: IR, ELF-olvasó, tábla – az IR és a beágyazott tábla bájtra egyezik), `driver`, `main` (build, run, ir, teszt, doksi, bevezeto, uj, frissit, --verzio), `doksi`, `teszt`, `embed` (`.incbin`) kész: `build.sh` → `build/aurela`, `aurela teszt tests/jellemzok` 228/228 zöld, a `run` / `build` működik. Kész még: `formazo` (fmt), `mer`, `repl` + `sorszerk`, `lsp` – az `fmt --ellenoriz`, a REPL és az LSP kimenete bájtra egyezik a `tools/referencia/aurela-3.5.0`-éval. Teljes IR-összevetés (`tools/ir_osszevet.py`): 487 .aur fájlon (példák, mérők, regresszió, jellemző- és hibateszt, aurela-linux) a `ir` stdout / stderr / kilépési kód bájtra egyezik a referenciával; `aurela teszt tests/jellemzok` 228/228 1 és több szálon; `test.sh` átírva. A `/root/.local/bin/aurela` symlink 2026-12-11 óta a `build/aurela`-ra mutat (a régi cél: `12-aurela-programnyelv.3.5.0/target/release/aurela`). Referencia: `archive/3.5.0-rust/*.rs` (a port forrása), `tools/referencia/aurela-3.5.0`
(a kimenet-összevetéshez), `tests/regi-rust/` (a régi cargo-tesztek). Terv: `~/.claude/plans/tervezd-meg-az-aurela-*.md`.
A lenti, régi (3.5-ös) szöveg útvonalai átalakultak: `src/*.rs` → `src/fordito/*.cpp`, `runtime/` → `src/runtime/`,
`regresszio/ meres/ editors/` → `tools/`. Ha valami hiányzik vagy hibás, itt kell újraírni.

---
# Aurela 3.5 és Aurela Linux (az Aurela 3.0 folytatása)

Az Aurela programnyelv és az **Aurela Linux** fejlesztése: egy disztribúció, amelyben a Linux kernel
fölött az init, a parancsértelmező, az alapeszközök, a csomagkezelő és a tűzfal Aurelában íródott,
a kernelbe pedig Aurelából fordított BPF-programok töltődnek. Saját kernel nem készül. A fordító
és a disztribúció egy tárolóban él; a felhasználó a VirtualBox-gépen fejleszt és próbál
(`aurela-linux/virtualbox.sh`).

A felhasználóval magyarul kommunikálj; a kód megjegyzései, a hibaüzenetek és a dokumentáció is magyarok.

## Olvasd el először
- `docs/terv-aurela-3.0.html` – a 3.0 terve: pillérek, mérföldkövek (2.1 … 3.0), meghozott döntések
- `docs/tanulmany.html` – miért Linux kernel + BPF, és miért nem saját kernel
- `docs/nyelv.md` – a nyelv élő leírása (ez ágyazódik a fordítóba, `aurela doksi`)
- `docs/bevezeto.md` – a bevezető (`aurela bevezeto`); a példáit a `bevezeto_peldai` teszt futtatja

## Honnan jött
- 2026-11-20: a `../04-aurela-programnyelv-v3.0.1` teljes másolata (`cp -a`, git-előzménnyel és a
  nem commitolt változásokkal) ide, a `12-aurela-programnyelv.3.5.0`-ba; itt készült a **3.5.0**
  (atomok, Elixir-elemek, C++-szerű async – lásd lent). A 04-es könyvtár érintetlen.
- 2026-11-15: a `../03-aurela-linux-2.0` teljes másolata (git-előzménnyel és a nem commitolt
  változásokkal, `cp -a`) ide, a `04-aurela-programnyelv-v3.0.1`-be; itt készült a **3.1.0**
  (átirányítás). A 03-as könyvtár érintetlen.
  Vigyázat: a másolt `target/`-ben a tesztbinárisok a 03-as fordító abszolút útját tartalmazták
  (`CARGO_BIN_EXE_aurela`) – másolás után `touch tests/*.rs`, különben a régi fordítót teszteli.
- 2026-11-12: a `../06-aurela-3.0` másolata (a git-előzménnyel együtt, a `3.0-fejlesztes` ágon),
  a 3.0 munkáinak végén: minden kiadási feltétel teljesül, csak a valódi gépes próba van hátra.
  A régi könyvtár érintetlen, kivéve, hogy a VirtualBox-gép („Aurela Linux”) lemezei és soros
  naplója ide, az `aurela-linux/ki/vbox/`-ba költöztek (`VBoxManage modifymedium --move`).
- Előtte: a 2.0.0-s fordító másolata (`02-sajat-fejlesztesu-programok/53-aurela-programnyelv`),
  2026-11-10-én.

## Felépítés
| útvonal | tartalom |
|---|---|
| `src/` | a fordító (Rust, ~8400 sor): lexer → parser → typeck → codegen (LLVM IR szöveg); `gpu.rs` a SPIR-V háttér |
| `runtime/onallo.c` | az önálló mód (`--cel onallo`, kísérleti) libc helyetti része |
| `src/kepesseg.rs`, `src/bpf.rs` | képesség-ellenőrző; BPF-háttér (IR, ELF-olvasó, beágyazott tábla) |
| `src/mer.rs` | az `aurela mer` parancs: fordítás, többszöri futtatás, a legjobb idő; mentés és összevetés |
| `src/fuggoseg.rs` | `aurela.toml`: keresési utak, függőségek (helyi / git), `aurela.lock` |
| `src/teszt.rs` | az `aurela teszt` parancs: a `test "név"` blokkok fordítása és futtatása (tesztenként külön folyamat) |
| `runtime/` | futtatókörnyezet (C) rétegenként, közös fejléc: `aurela_rt.h`. `mag.c` (ARC, COW, string, lista, szótár, hibák) ← `async.c` (ütemező lusta szálkészlettel, időzítők, `main`) ← `io.c` (fájl, külső program), `gpu.c` (OpenCL), `bpf.c` (BPF-betöltő, mapek). Az io és a gpu csak akkor fordul a programba, ha a generált kód hív belőle (`driver.rs`: `RUNTIME_RETEGEK`) |
| `examples/`, `tests/examples.rs` | példák és a rájuk épülő tesztek |
| `tests/jellemzok/*.aur` | jellemzőnkénti tesztek `test` blokkokkal (az `aurela teszt` futtatja); a `seged/` segédmodulok |
| `tests/hibak/*.aur` | hibaüzenet-tesztek: az első sor a várt üzenet (`# hiba: sor:oszlop: szöveg` vagy `# futás: szöveg`) |
| `tests/jellemzok.rs` | a fenti kettő futtatója, a tesztelő, a rétegek és a statikus fordítás tesztjei |
| `meres/` | mérőkészlet: 9 rögzített program (`aurela mer`), `alap-2.0.txt` a telepített 2.0.0-val mért alap (`aurela mer --fordito ~/.cargo/bin/aurela --ment meres/alap-2.0.txt`) |
| `aurela-linux/` | a disztribúció (leírás: `aurela-linux/README.md`): `init/` (PID 1 + beépített vészhéj), `nxsh/` (a natív parancsértelmező: elemző, végrehajtó, sorszerkesztő, Tab-kiegészítés), `proba/` (segédprogram), `epit.sh` (initramfs bsdtar mtree-ből, root nélkül), `indit.sh` (QEMU, soros konzol), `proba.sh` (automatizált próba) |
| `regresszio/` | a meglévő 17 Aurela-program forrásai (127 `.aur` fájl, másolat a `19-aurela-programok`-ból) |
| `editors/`, `telepit.sh` | szintaxiskiemelés és telepítő |

## Parancsok
```
cargo build --release              # fordító: target/release/aurela
cargo test --release               # 102 egység- + 24 példa- + 32 jellemzőteszt (köztük az nxsh -c, a vedett, a BPF-példák, az Aurela Linux könyvtárai, X-e és böngészője)
target/release/aurela teszt tests/jellemzok    # (AURELA_SZALAK=1-gyel is!) csak a nyelvi jellemzők (196 test blokk), részletes kimenettel
regresszio/ellenoriz.sh            # mind a 17 meglévő programnak le kell fordulnia
regresszio/kimenet.sh              # 2.0 és 3.0 kimenete azonos (24 futás: öntesztek, nxbash -c, kereszt-titkosítás); ~2 perc
target/release/aurela mer --osszevet meres/alap-2.0.txt   # mérőkészlet a 2.0-s alaphoz képest
aurela-linux/proba.sh              # QEMU, 8 rész: önellenőrzés (BPF, tűzfal), nxsh, vészhéj, leállás, hálózat + csomag, telepítés, X + böngésző; ~4 perc
aurela-linux/indit.sh              # interaktív indítás a soros konzolon (kilépés: kikapcsol)
aurela-linux/virtualbox.sh letrehoz|indit|frissit|soros|leallit   # VirtualBox-gép (a felhasználó ebben fejleszt)
```
Állapot (2026-11-10, a 2.1 után): minden teszt sikeres, 17/17 regressziós program lefordul.

**Ne futtasd a `telepit.sh`-t kérés nélkül:** felülírná a `~/.cargo/bin/aurela` 2.0.0-s fordítót,
amelyet a felhasználó többi projektje használ. Fejlesztés közben a `target/release/aurela` a fordító.

## Szabályok
- A 2.0-s programoknak változatlanul fordulniuk kell; minden változtatás után `cargo test` és
  `regresszio/ellenoriz.sh`.
- A `regresszio/` fájljait ne módosítsd, hogy a fordító átmenjen; ha egy nyelvi változás töri őket,
  azt jelezd.
- Új nyelvi elemhez: teszt, `docs/nyelv.md` frissítése, a szerkesztő-kiemelések kulcsszavai.
- Új jellemző tesztje `tests/jellemzok/`-ba kerül `test` blokként, új hibaüzeneté `tests/hibak/`-ba
  (a fejléc sora számít: a várt sorszám a fejléccel együtt értendő).
- Új rendszerfüggvény: egy sor a `typeck.rs` `rendszer_fn` táblázatába + a C-függvény `runtime/io.c`-ben
  (`aur_<modul>_<név>`, az argumentumok kölcsönzöttek, nem kell elengedni) + `docs/nyelv.md`.
- A futtatókörnyezetben alsó réteg nem hivatkozhat felsőre (a mag az async-re horoggal:
  `aur_task_destroy_hook`); a rétegek közti belső nevek `BELSO` jelölést kapnak a fejlécben.
- Kulcsszavak angolul (`fn`, `record`, `enum`, `match`, `packed record`, `unsafe module`),
  könyvtárnevek magyarul (`rendszer`, `halo`, `bajtok`).
- Korlát megsértése (GPU, BPF) fordítási hiba legyen, a sor és az ok megnevezésével.

## Meghozott döntések (részletek a tervben)
- BPF-függvény jelölése: `@bpf("xdp")` annotáció.
- Fix szélességű számok túlcsordulása minden profilban futásidejű hiba; körbefordulás: `+%`, `-%`, `*%`.
- Rendszerprogramok: statikus, musl-lel szerkesztett binárisok (`--statikus`).
- Sorrend: 2.1 alapozás → 2.2 rendszermag (Aurela Linux 0.1: QEMU, Aurela init PID 1, nxbash)
  → 2.3 enum/match és alapeszközök → 2.4 BPF → 2.5 hálózat, csomagok (0.2) → 2.6 BPF II., sebesség
  → 2.7 eszközök, telepítő → 3.0 (Aurela Linux 1.0).

## Hol tartunk: a 2.1 (alapozás) kész
- `test "név"` blokkok, `assert`, `aurela teszt [fájl | könyvtár] [--szuro]`; jellemzőnkénti és
  hibaüzenet-tesztek. A `test` és az `assert` környezetfüggő, nem foglalt szó.
- A futtatókörnyezet rétegekre bontva (mag · async · io · gpu).
- Lusta szálkészlet: a program egy szálon indul (hello: 1,66 ms → 0,97 ms, ebből ~0,75 ms a folyamatindítás).
- Egész osztás / maradék nullával és `MIN / -1`: futásidejű hiba sorszámmal.
- Figyelmeztetés az `enum`, `match`, `extern` névként való használatára.
- `--statikus`: musl-lel (a gépen telepítve: `musl-clang`, `musl-gcc`) statikus bináris; a hello
  93 KB, megosztott könyvtár nélkül fut. Mind a 73 jellemzőteszt átmegy statikusan mindkét
  fordítóúton, és a 17 regressziós program statikusan is lefordul (nxbash: 186 KB, fut).
  Statikus binárisban saját x86-64 kontextusváltó fut (a musl-ben nincs ucontext), a GPU kikapcsol.
  `AURELA_STATIKUS_CC=musl-gcc` a gcc-s utat választja (az IR-t ilyenkor a clang fordítja tárgykóddá).
- Mérőkészlet: `aurela mer [--ismetles N] [--ment f] [--osszevet f] [--fordito aurela]`.

Ismert, nyitott megfigyelések (a 2.6 sebességmunkájához):
- `meres/lambda` ~12%-kal lassabb a 2.0-nál. Ok: a lusta szálkészlet óta a `main` a főszálon fut,
  ahol a glibc malloc a fő arénát használja (a 2.0-ban egy munkaszál arénáját). Azonos
  szálszámnál (`AURELA_SZALAK=1`) a 3.0 a gyorsabb (157 ms a 172 ellen). `MALLOC_TOP_PAD_=8M` +
  `MALLOC_TRIM_THRESHOLD_=16M` mellett 125 ms, de a hatás küszöbszerű, ezért nincs beépítve.
- `meres/rekurzio` ~6%-kal lassabb: a `fib` gépi kódja bájtra azonos, csak a címe más (kódelhelyezés).
- A `--statikus` nem állít be hordozható CPU-szintet; QEMU-hoz / más gépre `--hordozhato` is kell.

## Hol tartunk: 2.2 (rendszermag → Aurela Linux 0.1) – kész
Az Aurela Linux 0.1 „kész, ha" feltétele teljesül: QEMU-ban a kernel az initramfs-ből Aurela initet
indít PID 1-ként, az nxsh promptot ad, és a `kikapcsol` szabályosan leállítja a gépet
(`aurela-linux/proba.sh`).

Kész:
- Táblázatvezérelt rendszerfüggvények (`rendszer_fn`): csatolás, leállítás, árvagyűjtés, környezet,
  könyvtárak, `io.kiir`, `io.hibat_ir`; `terminal` modul (átvétel, nyers mód, billentyű);
  csővezetékek folyamatcsoportban átirányításokkal, munkák (Ctrl+Z, folytatás). Magyar hibaokok.
- Szövegliterálban `\e \r \xHH \u{…}`.
- Aurela init: csatolások, `/dev/stdin` stb. hivatkozások, árvagyűjtés, a héj újraindítása,
  leállás a héj 200 / 201-es kódjára; vészhéj (`aurela.veszhej` vagy ha a héj nem indul).
- Kezelhető futásidejű hibák: `rendszer.vedett(async_hívás)` → `Task[T!]`. Megvalósítás: a feladat
  `vedett` jelzője (`Spawn { vedett }`), `aur_fail_hook` → `longjmp` a feladat saját vermén a
  `vedett_futtat`-ba (`runtime/async.c`), az állapotzár elengedése. Az init minden munkarésze és az
  nxsh minden parancssora védetten fut; `aurela.hibateszt` szándékos hibát vált ki az initben.
- nxsh 2 natívan (`aurela-linux/nxsh`): lásd `aurela-linux/README.md`. Tab-kiegészítés, előzmények,
  munkakezelés; a gazdagépen pszeudoterminálon is kipróbálva.

- Fix szélességű számok: `u8 u16 u32 u64 i8 i16 i32 f32` (`Ty::Fixed(FixInt)`, `Ty::F32`), `+% -% *%`,
  túlcsordulás futásidejű hiba (LLVM `*.with.overflow`), átváltás tartomány-ellenőrzéssel
  (`TExprKind::Atvalt`), konstansok (`ConstVal::Fixed/F32`). Tárolás: mindig 64 bit, normalizálva
  (előjeles: sext, előjel nélküli: zext); az f32 double-ként, minden művelet után kerekítve.
  Futásidejű fajták: `K_F32`, `K_U64` (kiírás, rendezés). GPU-n még nem.

- `bajtok` típus (`Ty::Bajtok`, futásidőben `AUR_BAJTOK`, `aur_bajtok` a `mag.c`-ben): környezetfüggő
  név (egy `bajtok` nevű függvény vagy rekord felülírja – a regressziós készletben van ilyen);
  helyben módosítás `ListMut::Bajt*`-tal, metódusok a `bajtok_method` táblázatban; nyers I/O:
  `fajl.olvas_nyers / ir_nyers`, `io.olvas_nyers / ir_nyers`.

- `unsafe module` + `extern "könyvtár" fn` (C-hívás, `TExprKind::KulsoHivas`, ABI-átalakítás a
  `kulso_hivas`-ban), `mutato` típus és `memoria` modul (`runtime/memoria.c`) csak unsafe module-ban;
  a `pub` felületen nem lehet mutató. A könyvtárak az IR elején `; aurela-konyvtar: név` sorként
  jutnak a szerkesztőhöz (`-l`). Példa: `examples/zlib`, libc-felület: `tests/jellemzok/seged/libc.aur`.

- Jelzések: `rendszer.jelzes([...])` → `Task[int]` (kezelő → cső → figyelőszál → a váró feladat
  teljesül; `async.c`), küldés, figyelmen kívül hagyás, `ctrl_alt_del_jelzes`, `rendszer.SIG*`
  konstansok. Az init jelzésre szabályosan leáll (SIGTERM → mindenki, SIGKILL, lecsatolás); a
  QEMU-próba a héjból küldött SIGTERM-et és a monitorról küldött Ctrl+Alt+Del-t is ellenőrzi.
- Javítva: egymagos gépen egy blokkoló hívás (waitpid, terminálolvasás) kiéheztette a többi
  feladatot. A blokkoló hívás `aur_blokkol_kezd/vege` között áll, és nem számít a szálkorlátba.
  Tanulság: a futtatókörnyezetet `AURELA_SZALAK=1`-gyel is tesztelni kell (a QEMU egymagos).

- Héjnyelv az nxsh-ban: `aurela-linux/nxsh/nyelv.aur` elemzi a szerkezetet (if / while / until /
  for / függvény / { } / && ||), a levél nyers csővezeték-szöveg, amelyet a végrehajtáskor az
  `elemzo` fejt ki; `$(…)` alhéjban (`/proc/self/exe -c`, a függvények forrásával), `$((…))`
  saját kiértékelővel; `test` / `[`, `break` / `continue` / `return`, `local`, `shift`, `read`.
  Interaktívan „hiányos:” elemzési hibánál folytatósor (`>`).

A 2.2 ezzel kész (a korlátok az `aurela-linux/README.md`-ben).

## Hol tartunk: a 2.3 (nyelvi mag I. és alapeszközök) kész
Nyelv:
- `enum` és `match` (a változatok rekordok az első, rejtett címkemezővel, futásidőben AUR_ENUM;
  a match if-láncra fordul, a nem teljes match fordítási hiba); az `enum` és a `match` kulcsszó.
- `T!E`: `Ty::Fallible(T, E)` (a sima `T!`-nál E = string, `Ty::hibas(t)`); a try csak azonos
  hibatípust ad tovább.
- Ennes: `Ty::Tuple`, `(a, b)`, `(x, _) := f()`; a típusleírót a kódgenerátor készíti.
- `$"…{kif}…"`: a lexer darabolja, a parser összefűzéssé alakítja (a sima `"…"` változatlan).
Eszközök (`aurela-linux/eszkozok`, /bin/alap): az első kör mellett sed, less, szerkeszto
(az init `EDITOR`-a), tar, gzip, gunzip (saját deflate / inflate, `tomorites.aur`); a regex-motor
közös (`regex.aur`). A 2.3 „kész, ha" feltétele a QEMU-próbában: lista, másolás, szerkesztés
(szerk), tömörítés, csatolás – csak Aurelában írt eszközökkel.

## Hol tartunk: a 2.4 (képesség-ellenőrző és BPF I.) kész
- Képesség-ellenőrző (`src/kepesseg.rs`): a típusellenőrző minden kifejezés után feljegyzi a
  függvény képességeit a forrás helyével (`FnChecker::feljegyez`, `FnKep`), és a hívásokat; a
  célok (`Cel::Gpu`, `Cel::Bpf`) tiltólisták, az ellenőrzés a hívási gráfon halad (rekurzió is).
  A GPU-ellenőrzés (`gpu::validate`) erre állt át.
- `packed record` (környezetfüggő `packed`): csak fix szélességű mezők, nagy végű sorrend;
  `Nev.olvas(bajtok, i) -> Nev!` (generált függvény: `packed_olvaso`, `aur_bajtok_mezo`),
  `Nev.meret()`; BPF-ben `Nev.olvas(cs, i)` → `TExprKind::Bpf(BpfOp::Olvas)`.
- `@bpf("xdp")` / `@bpf("tracepoint/kat/nev")` (`TokenKind::At`, `Function.bpf`), `bpf` modul
  (`bpf.Xdp`, `bpf.Tracepoint` = `Ty::BpfKorny`; konstansok, `pid/ido/cpu/veletlen`, `betolt`,
  `levalaszt`). A BPF-modul szótár modulváltozói BPF-mapek (`TProgram.bpf_mapok`); elérésük
  `RtCall bpf_map_*` – natívan `runtime/bpf.c`, BPF-ben segédfüggvény-hívás.
- `src/bpf.rs`: BPF-IR (programonként `aurela/<n>` szekció, minden belső függvény alwaysinline,
  rejtett hibajelző; futásidejű hiba = megszakítás), clang `--target=bpf -mcpu=v3` (előjeles
  osztás emulálva), saját ELF-olvasó, a natív programba ágyazott tábla (`aur_bpf_programok`,
  `aur_bpf_mapok`). `runtime/bpf.c`: bpf() rendszerhívás, map-áthelyezés, ellenőrző-napló,
  XDP: BPF_LINK_CREATE, tracepoint: perf_event_open + SET_BPF (a tracefs-t szükség esetén csatolja).
- `csak_bpf`: a BPF-környezetet használó függvények a natív kódból kimaradnak; natív kódból hívni
  őket fordítási hiba (`bpf_ellenoriz`).
- `aurela build --cel bpf x.aur`: csak a BPF-objektum (main nélkül is). `AURELA_BPF_IR=<könyvtár>`.
- Példák: `examples/szuro` (XDP, a vezérlő és `--proba`; UDP egy unsafe module-on át),
  `examples/figyelo` (tracepoint). Az initramfs-ben `/bin/szuro`, `/bin/figyelo`; a QEMU-próba
  önellenőrzése valódi csomagokat dobat el a loopbacken. A „kész, ha” feltétel teljesül.

Nyitott (a 2.6-hoz): az ellenőrző hibáinak visszafordítása Aurela-sorra (most a napló vége
jön), BTF, tömb map és gyűrűpuffer (`bpf.Gyuru`), packed record írása a csomagba, tc / LSM,
a modulváltozó-map `pub` elérése más modulból (most a BPF-modul függvényein át).

## Hol tartunk: a 2.5 (nyelvi mag II., hálózat, csomagok → Aurela Linux 0.2) kész
A „kész, ha” feltétel teljesül (proba.sh 6. rész): a QEMU-ban futó rendszer DHCP-vel hálózatra
csatlakozik, a gazdagépen futó tárolóból aláírt csomagot tölt le és telepít, a tűzfal
szolgáltatásként fut az eth0-n (XDP).
- `halo` beépített modul (`runtime/halo.c`): TCP, UDP, felületek, saját DNS-feloldó.
- Modulkeresés: belépő könyvtára → `aurela.toml` `utak` → `AURELA_UT`. Saját modul elfedi az
  azonos nevű beépítettet (a regressziós készlet saját `halo` modulja miatt), `module main` nem.
- `rendszer.modul_betolt`, `veletlen_bajtok`, `var_ra`, `indit_kimenettel`.
- `aurela-linux/konyvtar/`: `kivonat` (SHA-256/512), `ed25519` (RFC 8032-vektorokkal és
  OpenSSL-lel összevetve), `json`, `http`; próbák: `konyvtar/proba/`.
- `aurela-linux/csomag` (csomagkezelő: aláírt index, SHA-256 csomagonként, függőségek, törlés;
  a tároló oldala: kulcs, keszit, index), `tarolo.sh` (mintatároló: szia + szia-adat; a kulcs
  a `ki/kulcs`-ban, nincs verziókezelve), `halozat` (DHCP-kliens Aurelában), `tuzfal`
  (XDP, változó IHL, SIGHUP-ra újraolvas, `--proba`), az init szolgáltatáskezelője
  (`init/szolgaltatas.aur`, `/etc/szolgaltatasok/*`, állapot: `/run/szolgaltatas/`).
- QEMU: `-nic user,model=e1000`; az e1000 modul a futó kernelből kerül az initramfs-be.

Nyelv:
- Generikusok: `fn f[T](…)`, `record Par[A, B]`; típusonkénti példányosítás a típusellenőrzőben
  (`Checker::fn_peldany`, `rekord_peldany`; a sablon AST-je `gen_fns` / `gen_records`, a
  rekordtábla `RefCell`), kikövetkeztetés egyesítéssel (`egyesit`), kiírva `f[int](x)`. A
  példány hibája a sablon modulját viszi (`CompileError::modul`) és megnevezi a példányt.
- Csatornák: `Csatorna[T]`, `csatorna[T](n)`, `kuld` → Task, `fogad` → Task[T!], `lezar`,
  `hossz`, `for x in cs`; futtatókörnyezet: `async.c` (AUR_TASK fajta saját típusleíróval,
  kívülről teljesülő feladatok).
- Async lambda (`async x => …`): belső async függvény + indító closure; az async függvény
  értékként is átadható (indító closure).
- Modulonkénti állapotzár (`aur_state_lock(m)`): csökkenő modulsorrend, sorrenden kívüli
  igénynél elengedés és sorrendben visszavétel; await mindet elengedi (`async.c`).
Nyitott: az `aurela.toml` távoli függőségei (most csak helyi `utak`), generikus megkötések,
generikus enum.

## Hol tartunk: a 2.6 (BPF II. és sebesség) kész
A „kész, ha” feltétel teljesül: az `orszem` LSM-program megfigyelő módban jelzi az
authorized_keys írását (proba.sh 1. és 6. rész); a mérőkészlet a 2.0-hoz képest nem lassabb
(`lambda` 0,91x, `rekord` 0,42x, a `rekurzio` 1,06x – a `fib` gépi kódja azonos, kódelhelyezés).
- `TStmt::Sor` sorjelölő (a típusellenőrző `block`-ja tesz minden utasítás elé); a BPF-háttér
  ebből LLVM-debuginformációt ad (DWARF 5, beágyazott forrás), clang `-g` → `.BTF` / `.BTF.ext`;
  az ELF-olvasó a func_info / line_info rekordokat is kiveszi; a betöltő BTF_LOAD után
  ezekkel tölt. Az elutasítás az Aurela-sort és az okot írja (`naplo_forditas`).
- LSM: `@bpf("lsm/<horog>")`, `bpf.Lsm` (`arg`, `utvonal`), `bpf.Ut` (`vegzodik`, `kezdodik`),
  `bpf.uid()`. A betöltő a vmlinux BTF-jéből oldja fel a horgot (attach_btf_id), a mezőeltolást
  (`aur.btf.file.f_path` áthelyezés) és a kfuncot (`aur.kfunc.bpf_path_d_path`,
  BPF_PSEUDO_KFUNC_CALL); csatolás: RAW_TRACEPOINT_OPEN. A környezet mezői `volatile` 8 bájtos
  olvasással (a darabolt olvasást a kernel elutasítja).
- `bpf.Gyuru[T]` (RINGBUF): BPF-ben `kuld`, natívan `fogad(ms)` (generált `<map>.fogad`).
- Sebesség: áthelyezés (`athelyezheto`, codegen) az `x = f(x)` / `xs[i] = f(xs[i])` mintára;
  a `main` munkaszálon fut (a főszál csak megvárja) – a glibc-aréna miatt, mint a 2.0-ban.
- GPU: `gpu.zip`, `f32` (4 bájtos float a GPU-pufferben, fp64 nélküli GPU-n is fut).
- `aurela-linux/orszem`, `proba/rossz_bpf.aur` (szándékosan elutasított program a próbához).
Nyitott: tc-programok, sched_ext, LSM tiltó mód; natív debuginformáció (gdb) a sorjelölőkből.

## Hol tartunk: a 2.7 (eszközök és telepítő) kész
A „kész, ha” feltétel teljesül (proba.sh 7. rész): az élő lemezképről (UEFI, OVMF) indított
rendszer a `telepito`-vel egy üres lemezre telepít, és újraindítás után a gép arról a lemezről
indul (telepített rendszer, `/adat` csatolva, a beírt adat megmarad).
- `konyvtar/lemez.aur`: GPT (védő MBR, CRC32, tartalékfejléc) és FAT32 (mkfs + 8.3-as fájlok,
  folytonos klaszterláncok); `sfdisk --verify` és `fsck.fat` szerint hibátlan.
- `uki.sh` (objcopy a systemd EFI-csonkjára), `lemezkep/`, `telepito/`, `konyvtar/particiok.aur`
  (PARTNAME a /sys/class/block-ból); az init csatolja az `aurela-adat` partíciót (élő / telepített).
- `fajl.meret`, `ir_helyre`, `olvas_helyrol`, `letrehoz_meret`; FAT-modulok (fat, vfat, nls_utf8).
- Fordítóeszközök: `aurela fmt` (`src/formazo.rs`, tokenazonosság-ellenőrzéssel, idempotens a
  teljes kódbázison), `aurela doksi <utak>` (`src/doksi.rs`), `aurela lsp` (`src/lsp.rs`, saját
  JSON; `loader::load_with` a nem mentett szöveghez).
Nyitott: a FAT hosszú fájlnevei (most 8.3), az adatpartíción a csomagok telepítése (a gyökér
initramfs), valódi gépen kipróbálva még nincs (a 3.0 feladata).

## Hol tartunk: 3.0 (kiadás → Aurela Linux 1.0) – folyamatban
Kész (3.0 I.):
- GPU: fix szélességű számok és rekordelemű listák (`gpu.map` / `gpu.zip`; a gazdagép a mezőket
  egymás után adja át, az f32 mező az alsó 4 bájton; a GPU-n a rekord a mezőire mutató pointer,
  csak olvasható). Képesség: `Rekord` (olvasás, GPU-n szabad), `RekordKeszites`, `RekordOsszevetes`.
- Futásidejű hiba a GPU-n is (rejtett hibarekesz minden GPU-függvényben, a kernel az első hibát
  `cmpxchg syncscope("device") monotonic`-kal a közös pufferbe másolja – a seq_cst rendszerszintű
  atomit a rusticl nem fordítja; `gpu_hiba` a `gpu.c`-ben): ugyanaz az üzenet és sor, mint a CPU-n.
- Javítva: előjeles fix szám negálása nem ellenőrizte a túlcsordulást (natív is); `aur_fail`
  sorosítva (több hibázó szál közül csak az első ír); a CPU-s visszaesés rekordelemnél `aur_retain`.
- Tűzfal három részből közös rekorddal (`szabaly.Esemeny`): XDP → gyűrűpuffer → vezérlő →
  `vizsgalat.pont` a GPU-n (pásztázásfigyelés, `vizsgalat <küszöb> <mp>`); a próba kitiltja a
  pásztázót. A gépen AMD Radeon (rusticl) van: a GPU-s út kipróbálható (`AURELA_GPU_MIN=1`).
- `regresszio/kimenet.sh`: a kiadási feltétel „azonos kimenettel” része.
- Alapeszközök: `ping` (`halo.icmp_*`: ping-socket, rootként nyers socket; a QEMU-próba 6. része) és
  `time` (`ido.mikro`, `rendszer.gyerek_cpu`), `top` (`eszkozok/top.aur`: billentyű- és időzítőfeladat
  egy csatornába; `-b` kötegelt mód).
Kész (3.0 II., nyitott kérdések):
- `init` blokk (környezetfüggő szó, `Item::Init`): `<modul>.__init` függvény a main-szerű
  szabályokkal (await, try → leállás); a kódgenerátor a `main` elején hívja őket a betöltés
  sorrendjében (`TProgram.initek`), így a tesztfuttató előtt is lefutnak.
- Generikus megkötések: `[T: Szam | Rendezheto | Kulcs]` (`ast::MEGKOTESEK`, a párhuzamos
  `megkotesek` mező); ellenőrzés a hívásnál (`gen_hivas`) és a rekordpéldánynál (`rekord_peldany`).
- `src/fuggoseg.rs`: `aurela.toml` `[fuggosegek]` (`ut` / `git` + `ref`), tranzitívan; git: tükör +
  `git archive` pillanatkép a gyorsítótárban (`AURELA_GYORSITOTAR`), `aurela.lock`, `aurela frissit`.
- A nyelvleírás „Nyitott kérdések” szakasza: tételesen a 3.x-re halasztva.
Kész (3.0 III., korlát-tesztek): minden GPU- és BPF-korlátra hibaüzenet-teszt (`tests/hibak/gpu_*`,
`bpf_*`, `packed_*`; 162 fájl). Közben javítva: `bpf.uid()` XDP-ben (BpfFolyamat), a képességek
sorrendje (előbb a típus szerinti heap-ok, a beépítettek forrásbeli néven), felsorolt érték nem
„rekord”, a gyűrűpuffer üzenete, `gpu.zip` hosszhibája sorszámmal, `@bpf` + `async` üzenete.
Kész (3.0 IV., sched_ext – kísérleti): `@bpf("sched_ext/<visszahívás>")`, `bpf.Utemezo`
(`arg`, `globalis_sorba`, `helyi_sorba` → kfunc `scx_bpf_dsq_insert`). A program összes ilyen
függvénye egy ütemező: `runtime/bpf.c` `utemezo_betolt` (PROG_TYPE_STRUCT_OPS, csatolás = a tag
sorszáma, horog = `sched_ext_ops`; MAP_TYPE_STRUCT_OPS + BPF_F_LINK, a `btf_fd` a program BTF-je
kell legyen – különben EINVAL; LINK_CREATE BPF_STRUCT_OPS). A programbetöltés közös része:
`prog_kesz`. `aurela-linux/utemezo` (`--proba` az önellenőrzésben). A kernelforrás:
`claude/11-kernel-custom/01-custom-kernel-01/build/linux-7.2.8`.
Kész (3.0 V., önálló mód – kísérleti): `aurela build --cel onallo` (`driver::link_onallo`): a mag.c +
`runtime/onallo.c` (`_start`, rendszerhívások, foglaló méretosztályokkal és nagyblokk-gyorsítótárral,
pontos `%g` nagy egésszel, strtod, qsort, towupper/lower), `-nostdlib -static -D__thread=
--gc-sections`; a nem elérhető képességeket a szerkesztő feloldatlan szimbólumaiból nevezi meg
(`onallo_kepesseg`). A glibc putc-makrója miatt a stdout / stderr valódi (üres) FILE. A
példaprogramok és a mérőkészlet kimenete azonos; a `lambda` ~2,6× lassabb.
Kész (3.0 VI., bevezető): `docs/bevezeto.md` (`aurela bevezeto`), 8 rész, a végén a
szógyakoriság-számláló (modul + tesztek + bináris). A `bevezeto_peldai` teszt (tests/jellemzok.rs)
végrehajtja: a `# fájl:` blokkokat kiírja, az ```sh blokkok `aurela …` / `./…` sorait futtatja, a
kimenetet a ```kimenet blokkal veti össze – a bevezető módosítása után is fusson. A nyelvleírás
fejléce, céljai, fájlfelépítése és eszközei frissítve; az `aurela uj` tesztblokkot is ad.
Valódi gépre előkészítve: a lemezkép parancssora `console=tty0 console=ttyS0 quiet` (a soros
port marad a fő konzol, a QEMU-próba ezen fut), az init a képernyőn (tty1) is indít egy héjat
(`nxsh --terminal /dev/tty1`, `AURELA_TERMINAL` a `terminal.atvesz`-ben; a próba 7. része a
QEMU-monitoron át gépel rá); az initramfs-ben e1000 / e1000e / igb / r8169 (+ realtek PHY előtte),
nvme, usb-storage, uas – az `epit.sh` a függőségeket a modinfo-ból sorrendbe teszi. Útmutató:
`aurela-linux/README.md` „Valódi gépen”.
VirtualBox (a felhasználó ebben fejleszt): `aurela-linux/virtualbox.sh`. Megmaradó változások: az
init egy „aurela-allapot” címkéjű ext4-et keres (`allapot_csatol`, a szuperblokk 1024+56 / +120),
és overlayt csatol a /bin /etc /lib /root /var fölé – `index=off,metacopy=off,redirect_dir=off`
kell, mert az initramfs alsó rétege minden indításkor új (különben ESTALE). Görgetés: `gorgeto`
(pszeudoterminál: `terminal.pty_*` az io.c-ben; a kimenet-elemző a `\r` + prompt újrarajzolást
sor-újrakezdésként kezeli, az alternatív képernyőt kihagyja); a héj `AURELA_INIT_HEJ`-ből tudja,
hogy az init indította (kikapcsol / ujraindit a gorgeto alól is).
Hátra: valódi gép (a felhasználó indítja).

## 3.1.0: átirányítás (`>`, `>>`, `<`, `2>`) – 2026-11-15
Kérés: „kacsacsőr (> vagy <), ami ugyanúgy működik, mint a bash-ban”. Döntés (a felhasználóval):
utasítás végén, `kif > "f"`; kifejezésen belül a `<` / `>` összehasonlítás marad.
- Parser: a `statement` `_` ága előbb `additive()`-ot elemez; ha utána átirányító jel áll
  (`atiranyito_jel`: `<`, `>`, két szomszédos `>`, a `2` + szomszédos `>`), `StmtKind::Atiranyit`,
  különben `expr_folytat` (comparison / and / or a már elemzett bal oldalról). Visszalépés nincs –
  a parser a blokklambdák után sorvége-tokent szúr be, ezért a `self.pos` visszaállítása hibás lenne.
- Típusellenőrző: a célok `string`-ek, `Kepesseg::Atiranyitas` (GPU-n, BPF-ben tiltott), a belső
  utasítás a sima kifejezés-utasítás szabályaival → `TStmt::Atiranyit { celok, body, line }`.
- Kódgenerátor: célonként `aur_io_atiranyit(fd, ut, hozzafuz, sor)` → mélység; a végén
  `aur_io_atiranyit_vissza(mélység)`; a `release_locals` (minden return / try-kilépés) a
  legkülsőig visszaállít (`Codegen.atiranyitasok`).
- Futásidő (`runtime/io.c`): verem a régi leírók `F_DUPFD_CLOEXEC`-másolatával, `dup2`, mutex;
  a `<` külön FILE-ból olvas (`bemenet()`), hogy a stdin pufferét ne rontsa. A `vedett` hiba után
  az `aur_vedett_hook` (async.c → io.c) állítja vissza a feladat indulásakori mélységre.
- Formázó: a `>>`, `2>`, `2>>` egy jel; a tokenazonosság mellett a szomszédosságot is ellenőrzi
  (`egybeirt_jelek`). Kiemelés: mind a négy szerkesztő.
- Tesztek: `tests/jellemzok/atiranyitas.aur` (7), `tests/hibak/atiranyitas_*`, `gpu_atiranyitas`,
  `bpf_atiranyitas`, parser- és formázó-egységteszt, `examples/atiranyitas.aur` (+ examples.rs).
- Ellenőrizve: a 17 regressziós program és mind az 58 meglévő belépési pont lefordul, egyik
  IR-jében sincs `aur_io_atiranyit` (nincs csendes jelentésváltozás).
Ismert: folyamatszintű (a közben futó más feladatok kiírása is a fájlba megy); nincs `2>&1`,
`&>`, `<<`, és értékadásban (`x := f() < "be"`) nem átirányítás.
Környezet (ezen a gépen, 2026-11-15): a shell PATH-ja `/root/.local/bin:/bin`, a `/bin` az Aurela
Linuxé (nincs `dirname`, `echo`, `sleep`; a `/bin/sh` az nxsh) – a `regresszio/*.sh` itt a
`dirname` miatt nem indul, `PATH=$PATH:/usr/bin` kell; nincs musl (`--statikus` nem próbálható),
python, perl. A `aurela_linux_bongeszo` teszt elbukik: az `aurela-linux/bongeszo/` könyvtár a
tárolóban (és a 03-ban) nincs meg – az átirányítástól független.

## 3.5.0: atomok, Elixir-elemek, C++-szerű async – 2026-11-20
Kérés: „ha kell, az aszinkron utasítás legyen hagyományos, úgy mint a C++-ban, valamint legyen
benne egy új változó, az atom, ami a változó neve maga a változó (mint az Elixirben); ha gondolod,
még pár dolgot átvehetsz az Elixirből”. Döntések (a felhasználóval): `std::async` + `future.get()`
minta a meglévő `async fn` / `await` mellett; nyílt `atom` típus; az Elixirből `|>`, ennes-minta,
`when`, `cond`. Leírás: `docs/nyelv.md` „Atomok”, „Elixirből átvett elemek”, „Hagyományos
(C++-szerű) aszinkron végrehajtás”.
- Atom: `TokenKind::Atom` – a lexer a `:név`-et akkor veszi atomnak, ha az előző token nem zárhat
  operandust (`lexer::atom_johet` / `operandus_vege`; a sor eleji `assert` után igen), így minden
  meglévő `x: int`, `{k: v}`, `f(x: 1)` változatlan. `Ty::Atom`, `ConstVal::Atom` → statikus,
  halhatatlan objektum a string elrendezésével (`AUR_ATOM = 9`, `aur_atom_type`, a
  `static_object` nevenként egyszer adja). A futtatókörnyezetben (`mag.c`): `fmt_obj` (önállóan a
  név, tárolóban `:név`), `aur_eq` név szerint, `aur_str_from_obj`, `aur_atom_szovegbol`
  (`atom("…")`: halhatatlan, hasítótáblában nevenként egyszer, spinzárral – az önálló módban nincs
  pthread). Szótárkulcs, rendezés, `Kulcs` / `Rendezheto`. `Kepesseg::Atom` (GPU-n, BPF-ben tilos).
  Az `atom` környezetfüggő név (mint a `bajtok`): a meglévő `x11.atom()` és `atom:` mező marad.
- Minta: `PatternKind::Tuple` / `Name`, `ast::MatchArm { patterns, guard, body }`; a típusellenőrző
  `match_stmt` + rekurzív `minta`. Őrfeltételnél rejtett `__illeszkedett` jelzővel fordul
  (`if not j and teszt { kötések; if őr { j = true; törzs } }`); az őrzött ág nem számít a
  teljességbe. Felső szinten nem felsorolt értéknél a puszta név kötés (`n when n > 0`).
- `cond` (környezetfüggő, csak utasítás elején + behúzott ágak) → `StmtKind::If` a parserben.
- `|>`: `TokenKind::Pipe`, `Parser::pipe` a comparison és az additive között (az utasítás-tartalék
  és az átirányítás is ezt hívja); `pipe_kifejt`: `x |> f(a)` → `x.f(a)` (pont-szintaxis),
  `x |> m.f(a)` → `m.f(x, a)`.
- Async: `ExprKind::AsyncInditas` (a parser az `async` után előre nézve dönt: lambda vagy
  `async(…)`); a típusellenőrző `async_inditas` belső async burkolót készít (`<sym>.inditasN`:
  paraméterei a függvényérték és az argumentumok, törzse `return f(args)`, async függvénynél
  `return await f(args)`) → `Spawn { halasztott }`. `Task`-metódusok a `method`-ban: `get` →
  `Callee::TaskGet` → `TExprKind::Await` (bárhol, a `can_await` nélkül), `wait` / `wait_for` /
  `kesz` → RtCall (`aur_task_var`, `aur_task_var_ig`, `aur_task_kesz` az `async.c`-ben).
  `wait_for`: külső kapcsoló-feladat, amelyet a figyelő feladat vagy az időzítő teljesít.
  Halasztott: `aur_task_halaszt(t, objektum-maszk)`, az `aur_await` indítja; a sosem indult
  feladat a megszűnésekor elengedi az objektum-argumentumait (`task_destroy`).
  Modulzár: a `get` / `wait` elengedi, mint az `await`; modulváltozót használó sima függvényben
  figyelmeztetés (`FnChecker::get_hely`, a `function` végén).
- Tesztek: `tests/jellemzok/{atom,minta,pipe,async_inditas}.aur`, 12 új `tests/hibak/` fájl,
  egységtesztek (lexer, parser, formázó), `examples/elixir.aur`, `examples/hagyomanyos_async.aur`
  (+ `tests/examples.rs`, szivárgás-ellenőrzéssel, 1 és 4 szálon). A `megkotes_hivas.aur`
  várt üzenete változott (a `Rendezheto` leírása az atomot is említi).
- Ellenőrizve: `cargo test` (a `aurela_linux_bongeszo` a hiányzó könyvtár miatt bukik, mint
  eddig), `aurela teszt tests/jellemzok` 196/196 (AURELA_SZALAK=1-gyel is), 17/17 regressziós
  program lefordul, és a 64 meglévő belépési pont (regresszió, példák, mérés, Aurela Linux) IR-je
  bájtra azonos a 3.1.0-éval (a két új deklarációs sort leszámítva).
Vigyázat ezen a gépen: az `aurela fmt` argumentum nélkül a teljes könyvtárat formázza és írja –
ellenőrzéshez `aurela fmt --ellenoriz <út>`. A `regresszio/kimenet.sh` itt nem fut (nincs `cmp`,
`md5sum`); a kimenet-összevetés helyett IR-összevetés készült (`git hash-object`).
Ismert: az atom kiírása önállóan a név (mint az Elixir `IO.puts`), ami szándékos; `when` / `cond`
környezetfüggő; az ennes-minta csak a `match`-ben (a `:=` szétbontásban nem).

## Grafikus felület (X11) – 2026-11-12
Kérés: „xorg kompatibilis grafikus felület xinit kompatibilis indítóval, mindent Aurelában”.
Kész (a fordító és a futtatókörnyezet változatlan; minden rendszerhívás unsafe module-on át):
- `konyvtar/unix.aur` (unsafe): Unix-socket (absztrakt is), nem blokkoló olvasás / írás, poll,
  open, ioctl (szám / be / ki), a SIGUSR1 figyelmen kívül hagyásának lekérdezése (sigaction).
- `xszerver/` → `/bin/Xaurela` (`/bin/X`): `kep.aur` (unsafe: pufferek calloc-kal, wmemset /
  memmove, fbdev mmap, 32 és 16 bit), `regio.aur` (téglalaplisták), `rajz.aur` (raszterezés:
  vonal, széles vonal, szaggatás, sokszög páros-páratlan / körüljárás, ív, szöveg, bitkép, másolás;
  a sérült terület gyűjtése), `betu.aur` (PSF1/2 + gzip a `tomorites` modullal; XLFD-változatok),
  `szerver.aur` (~3400 sor: kliensek, erőforrások, ablakfa és látható régiók, Expose /
  VisibilityNotify, mozgatáskor tartalommásolás, események és terjedés, aktív / passzív /
  implicit fogás, ReplayPointer, Enter / Leave, fókusz, szoftveres kurzor, minden alapkérés,
  BIG-REQUESTS), `bemenet.aur` (evdev, EVIOCGRAB, relatív / abszolút mutató, görgő),
  `billentyuzet.aur` (us, hu), `szinek.aur` (rgb.txt-nevek), `kurzor.aur` (beépített alakok),
  `main.aur` (X-parancssor, zárfájl, KD_GRAPHICS a /dev/tty0-n, XFree86_VT, SIGUSR1 a szülőnek,
  `-fej-nelkul`, `-kep` PPM, `-bemenet` próbacső).
- `xinit/` → `/bin/xinit`, `/bin/startx`: xinit(1)-parancssor; a szerver a `rendszer.csovezetek`
  háttérmunkájaként (napló: `/var/log/Xaurela.n.log`), a kész-jelzés a socketen.
- `konyvtar/x11.aur` (kliens-könyvtár), `konyvtar/xproto.aur`; kliensek: `xterminal/` (`vt.aur`:
  VT100 / xterm-értelmező tesztekkel), `ablakkezelo/`, `xora/`; próbakliens: `proba/xkliens.aur`.
- epit.sh: a binárisok, `/etc/X11/xinit/xinitrc`, `/etc/X11/ablakkezelo.menu`, a betű
  (`AURELA_BETU`, alapból a gazdagép Lat2-Terminus16-ja), a psmouse modul.
- Próbák: `cargo test` → `aurela_linux_x`; `proba.sh` 8. része (UEFI-framebuffer, a QEMU
  `vmport=off`-fal: relatív PS/2-egér); kézzel a gazdagépen: xprop, xmessage, st, a gazdagép
  xinit-je az Xaurelával. `virtualbox.sh tablet`: USB-tablet a VirtualBox-gépben.
Tanulságok: a rendszer.indit gyermeke alapértelmezett jelzéskezelést kap (a SIGUSR1-kézfogás
helyett a socket); az st a VisibilityNotify-ig nem rajzol; a QEMU vmmouse-a (vmport) a
monitor mouse_move-jára nem ad abszolút eseményt (a próba ezért vmport nélkül fut).
A simpledrm (VirtualBox, UEFI) fbdev-emulációja az mmap-elt írásokat 50 ms-onként viszi ki (deferred
I/O, ~20 kép/s, szaggató egér): az Xaurela minden kör végén `fsync`-et hív a /dev/fb0-ra
(`kep.fb_kiad`). A `kikapcsol` / `ujraindit` nem-init héjból SIGPWR / SIGTERM az initnek
(csak ha a /proc/1/comm „init” és van /etc/szolgaltatasok); a menüben is ott van.
Nyitott: XKB, RENDER, MIT-SHM, XInput2 (GTK / Qt ehhez kell), nagy végű kliensek, VT-váltás,
hozzáférés-ellenőrzés (MIT-MAGIC-COOKIE), a halott billentyűk (hu: ékezetek AltGr-rel).

## Böngésző – 2026-11-13
Kérés: „webböngésző Aurelában a Chromium mintájára az Aurela Linuxba, neve bongeszo”.
Kész (a fordító és a futtatókörnyezet változatlan): `aurela-linux/bongeszo/` → `/bin/bongeszo`
(az ablakkezelő menüjében is), leírás: `aurela-linux/README.md` „Böngésző”.
- Folyamatmodell: böngészőfolyamat (felület, előzmények, raszterezés) + lapnként egy megjelenítő
  (`/proc/self/exe --megjelenito @socket lap`): letöltés, HTML / CSS, kaszkád, elrendezés →
  rajzlista (`rajzlista.aur`) Unix-socketen (`uzenet.aur`: hossz + típus + adat). Összeomlás →
  „Hoppá!” lap; Esc a megjelenítőt állítja le. A linkkattintást a böngésző kezeli (a rajzlista
  területei abszolút címmel), a többit (űrlap) a megjelenítő.
- Hálózat: `konyvtar/tls.aur` (TLS 1.3 kliens, X25519 + AES-128-GCM / ChaCha20-Poly1305),
  `konyvtar/titkos.aur` (RFC-tesztvektorok), `ed25519.x25519`. Valódi szerverekkel kipróbálva
  (Google, Wikipédia, HN, DuckDuckGo, GitHub, index.hu).
- Tanúsítványok (2026-11-13, második kérés): `konyvtar/x509.aur` (lánc a gyökértárig, SAN,
  idő, CA-jelző; hibakódok a Chromiuméi), `alairas.aur` (RSA PKCS#1 / PSS, ECDSA P-256 / P-384,
  Ed25519), `nagyszam.aur` (Montgomery), `kivonat.sha384`; a TLS a CertificateVerify-t is
  ellenőrzi; gyorsítótár: gép + a lánc kivonata. Böngésző: „A kapcsolat nem privát” oldal,
  `bongeszo-tovabb:` → `tls.kivetel(gep)`. Gyökértár a képben: `/etc/ssl/certs/ca-certificates.crt`
  (`epit.sh`); az óra az RTC-ből (RTC_HCTOSYS) – rossz óránál ERR_CERT_DATE_INVALID.
  Javítva közben: a tartalék betű jelei a gyorsítótárból 0-ként jöttek vissza (doboz a jel helyén).
- Elrendezés: blokk, inline, float / clear / BFC, táblázat, flex, rács (oszlopok), listák,
  űrlapelemek. Kaszkád: szabályindex + az ősök kulcsainak számlálója (Wikipédia, 22 ezer
  csomópont: 1,8 s → 0,56 s).
- `--kep url ki.ppm [szél]`: fej nélküli kép (a próbák ezt használják; X nélkül is fut).
- `x11.kep_ir` (PutImage sávokra bontva); `raszter` unsafe module (wmemset / memmove).
Tanulságok: a nyelvben nincs lista-összefűzés (`+`), modulszintű névvel azonos helyi név, és a
kifejezésen belüli `else =>` – ezeket kerülni kell; a beágyazott inline-blokk sorrendezése
mentse és állítsa vissza a külső darablistát (különben elemek a (0,0)-ra kerülnek).
- JavaScript (2026-11-13, harmadik kérés: „a böngészőt készre, JavaScript, CSS – mint a Chromium”):
  `jselemzo` (lexer + elemző → AST-aréna, `Cs` rekordok indexekkel), `jsgep` (értékek `Ert`,
  objektumok `Obj` a `h` tömbben, környezetek `Kor` – lezárás nélkül újrahasznosulnak; `jel`:
  return / break / continue / throw / időkorlát; osztályok, Promise, await beágyazott
  eseményhurokkal, időzítők), `jsbeep` (beépítettek; natív azonosítók 1100–1999), `jsregex`
  (visszalépéses regex), `jsmat` (libm, ecvt: a JS számkiírása), `jsdom` (DOM, események,
  window, fetch / XHR; natív azonosítók 10000+). A natív hívás visszahívással megy a jsgep-ből
  (a modulok nem importálhatják egymást körbe). Próba: `bongeszo/jsteszt.aur`.
  A megjelenítő: szkriptek → stílusok → DOMContentLoaded / load → `js_utan` (új szkriptek, a DOM
  visszavétele, újraszámolás); kattintás / billentyű JS-eseményekkel burkolva; az időzítők az
  eseményhurokban (poll a következő időzítőig). A kaszkád preorder bejárással megy (a JS-ből
  jött csomópontok indexe nem dokumentumsorrendű). Az elrendezés `T_DOBOZ` jelölőkből adja a
  dobozokat (getBoundingClientRect) és a `TER_JS` kattintásterületeket.
- CSS ugyanekkor: `::before` / `::after` (a kaszkád `stilus.alelemek()`, a megjelenítő a
  rajzoláshoz valódi csomópontokként szúrja be: `alelemes_dom`), clearfix, `:checked` és társai,
  abszolút / fix pozicionálás tartalmazó blokkal (`poz_verem`, a bottom-osak utólag), z-index
  szerinti festés, háttérkép (`HATTER_ALAP + csomópont` azonosítóval tölti a megjelenítő; a
  stíluslap relatív url()-jei a stíluslaphoz képest), lineáris színátmenet sávokban, a blokk
  szövegdekorációja a szövegre is. Javítva: a HTML-elemző eldobta a `<script>` tartalmát; a
  CSS-elemző határon túl olvasott lezáratlan idézőjelnél (index.hu).
Tanulságok: a `bajtok` és a szótár érték szerint adódik át (a függvény új értéket adjon vissza);
a többsoros lambda hívásargumentumként nem megy (segédfüggvény kell); a modulváltozó mindig
privát (lekérdező függvény kell); egy lista helyben bővítése előtt ne legyen róla másik
hivatkozás (különben minden push másol – négyzetes idő).
Nyitott: OCSP / CRL / CT, P-256 kulcscsere, generátorfüggvény, ES-modulok, Canvas, webes
betűtípus, WebP / SVG / progresszív JPEG, `grid-template-areas`, CSS-animáció, `:hover`,
vágólap, nagyítás.

## Valódi gépes javítások – 2026-11-13
- A 128 GB-os SSD-n (a frissítés: `../13-128gb-os-ssd-re-aurela-linux/aurela_ssd --frissit`, sudo) a
  `top` szerint előbb egy `sh`, majd az init (PID 1) pörgött. Ok: a fő héj a soros konzolon (ttyS0) fut,
  amelyre valódi gépen semmi nincs kötve. Fájlvégnél az nxsh tartalék sorolvasása és az init
  vészhéja (`io.sor()` → `""`) üres sornak vette, és végtelen ciklusban promptot írt. Javítva:
  mindkettő `terminal.billentyu()`-vel olvas, és a fájl végét külön kezeli (a vészhéj ilyenkor 30 mp-et vár).
- `kepernyokep/` → `/bin/kepernyokep` (PrintScreen → PNG az `/adat/kepernyokepek`-be; szolgáltatás
  `--figyel`, az X alatt az Xaurela `bemenet.kepernyokep` indítja).
- IDEIGLENES: `diag/` → `/bin/diag` szolgáltatás (`/adat/aurela-diag/diag-N.txt`), és az init
  naplója a `/run/init.naplo`-ban is. A hiba igazolása után a `diag` kivehető az `epit.sh`-ból.

## Környezet
Linux 7.2.8 x86-64; `nxcc`, `clang`, `llc` (BPF-céllal), `bpftool`, `qemu-system-x86_64` telepítve.
A kernel BPF LSM, sched_ext, BTF és XDP támogatással fordult. Kapcsolódó korábbi munkák:
`claude/11-kernel-custom/` (saját kernelkonfiguráció, C-modulok), `19-aurela-programok/07-nxbash`.

## Claude Code az Aurela Linuxban – 2026-11-13
Kérés: „a fő célom, hogy a 128 GB-os SSD-n az Aurela Linuxban fejlesszek veled”. `aurela-linux/claude-keszlet.sh`
(leírás: README „Claude Code az Aurela Linuxban”): a gazdagép claude-ja, bash, git, GNU-eszközök és a glibc
az állapotpartíció felső rétegébe; initramfs: `/lib64 → lib`, `/usr/lib → ../lib`. QEMU-ban kipróbálva
(héj, hálózat, `claude --version`, `claude -p` → „Not logged in”, git, curl TLS). A claude.ai a Cloudflare
miatt a `bongeszo`-ban nem nyílik meg: bejelentkezés `claude setup-token`-nel vagy másik eszközön.
Az `aurela_ssd --frissit` nem ír, ha az asztali környezet felcsatolta az AURELA-ADAT-ot (`udisksctl unmount`).
Fordító és forrás is az SSD-n: a `/usr` megmaradó réteg lett; a készlet: aurela, clang / lld / binutils,
fejlécek, gcc crt, musl, C.utf8, Rust; a forrás a `/root/aurela`-ban. QEMU-ban `cargo build` és 169/169
jellemzőteszt. A `C.utf8` nélkül a `nagybetus()` az ékezeteseket nem alakítja (setlocale a `async.c`-ben).


## Böngésző – Chromium felé, 1. szakasz (2026-11-14)
Kérés: „próbáld megírni Aurela nyelven a Chromiumot” → a meglévő `bongeszo` továbbfejlesztése
(terv: felület, hálózat, megjelenítés, JS-motor; a korlátok listája a README-ben).
- `:hover` / `:focus` / `:focus-visible` / `:focus-within`: a `css.aur` álosztályként tárolja,
  a `stilus.aur` illeszti (`allapot_beallit(d, eger, fokusz)`, `dinamikus_szabaly_van`). Új
  üzenet: `uzenet.MOZGAS` (x, y; -1, -1 = elhagyta). A böngésző legfeljebb 25/s-mal küldi
  (`mozgas_kuld`, görgetéskor és kilépéskor is); a megjelenítő az elrendezés dobozaiból keresi
  a legbelső elemet, és csak elemváltáskor, csak ha van dinamikus szabály, számol újra.
- Próba: `bongeszo/proba_megjelenito.aur` (X nélkül, valódi megjelenítővel); stilus-teszt.
- Mentés a változtatások előtt: `/adat/claude/01-rendszer-programozas/01-aurela-chromium/mentes-bongeszo-konyvtar-2026-11-14.tar.gz`
  (a `bongeszo/` nincs gitben).

## Új könyvtár: 03-aurela-linux-2.0 – 2026-11-15
A `/root/aurela` másolata (a git-előzménnyel és a nem commitolt változásokkal; a `target/` és a
`session-start*.sh` nélkül). **Hiányzik a `aurela-linux/bongeszo/`**: a régi gépen szimbolikus link
volt (`/adat/claude/01-rendszer-programozas/01-aurela-chromium/bongeszo`), ezen a gépen nincs meg –
ezért bukik az `aurela_linux_bongeszo` teszt, és az `epit.sh` sem fut végig, amíg vissza nem kerül.
Ez a gép maga az Aurela Linux (valódi gép, Acer, AMD Renoir; az SSD állapotpartícióján dolgozunk):
- a `/bin/sh` az nxsh – a GNU `gunzip` / `zcat` (sh-szkriptek) ezért nem futnak: `gzip -dc`;
  bonyolultabb parancsot bash-szkriptfájlba írva futtass (`bash x.sh`);
- nincs gcc, perl, bsdtar, qemu, musl-gcc: az `epit.sh` / `proba.sh` / kernelfordítás a gazdagépen
  (CachyOS, `nvme1n1p2`, btrfs `subvol=@`) megy. A kernelmodulok ott vannak:
  `/usr/lib/modules/7.2.8-nyufo` (csak olvasva csatolható: `mount -o ro,subvol=@ /dev/nvme1n1p2 …`);
- a gazdagépről átvett `insmod` (kmod) nem indul (libcrypto) – az Aurela `insmod`-ja kell.

## Hang (ALSA) – 2026-11-15
Kérés: hanglejátszás a kernelben (a `radio` lejátszó: „nincs /proc/asound”). A kernel minden
hangmeghajtót modulként fordít (`CONFIG_SND_*=m`), újrafordítás nem kell; a kép a modulok nélkül készült.
- `konyvtar/kevero.aur`: ALSA control-ioctl-ek libasound nélkül (ELEM_LIST / INFO / READ / WRITE,
  a szerkezetek eltolásai a fájl elején), `alapbeallitas` (a HDA Master 0 % + némítva indul); tesztek.
- `eszkozok/keveres.aur` → `kevero`; `rendsz.aur`: `insmod`, `lsmod` (az `alap` többhívású binárisban).
- `epit.sh`: `50-hang` szolgáltatás (`kevero --alap --var`); a `HANG_MODULOK` lista már előtte bekerült.
- `init/main.aur`: az `allapot_csatol` után még egyszer `modulok_betoltese` (az állapotlemez
  `/etc/modulok`-ja; EEXIST nem hiba).
- A futó rendszeren ÁTMENETI megoldás (az új lemezképig): a 27 modul a `/lib/modules/hang/`-ban,
  `/etc/szolgaltatasok/06-hangmodulok` (insmod) és `07-hang` (kevero), a bináris:
  `/usr/local/lib/aurela-hang/alap` – az új képpel törölhetők.
- A gépen: 0. kártya HDMI (ATI R6xx, `pcmC0D3p`, `pcmC0D7p`), 1. kártya ALC256 (`pcmC1D0p`, hangszóró
  és fejhallgató). A `radio` alapból az első eszközt (a HDMI-t) választja: `--eszkoz /dev/snd/pcmC1D0p`.
Nyitott: a hangerő mentése / visszaállítása (alsactl store / restore megfelelője), az AMD ACP
(digitális mikrofon), a `radio` alapeszköz-választása (analóg kimenet előnyben).

## nxeditor (alapértelmezett szerkesztő) – 2026-11-15
Kérés: „Aurela nyelven egy editor, neve nxeditor, az legyen az alapértelmezett editor, grafikus,
több lappal”. A forrás a szomszédos `../05-nxeditor`-ban (leírás: annak README-je; a fordító és a
futtatókörnyezet változatlan). Itt változott: `init/main.aur` (`EDITOR` / `VISUAL` = `nxeditor`),
`epit.sh` (`/bin/nxeditor` a `NXEDITOR_FORRAS`-ból, alapból `../../05-nxeditor`; menü:
`Szerkesztő = nxeditor`). X nélkül az nxeditor a `szerkeszto`-t indítja, így a konzolon sem törik el.
A futó gépen a `../05-nxeditor/telepit.sh` tette be (`/bin/nxeditor`, menü, `~/.nxsh_beallitas`,
`/etc/bash.bashrc`). Próba: fej nélküli Xaurela `-bemenet` csővel + `-kep` képernyőképpel.

## 3.5.1: interaktív mód (REPL) – 2026-11-26
Kérés: „ha argumentum nélkül indítod az aurelát, váltson át olyan módba, mint a python”.
`src/repl.rs` (`main.rs`: argumentum nélkül `repl::futtat`). Minden bevitelnél a teljes munkamenet
újrafordul (`use` + definíciók modulszinten, utasítások egy `main`-ben) és lefut; a kimenetben
egy jelölő (`\x01aurela-repl\x01`, stdout-ra és stderr-re, `use io as __repl_io`) után áll az új
utasításé. Kifejezésnél előbb `__repl_io.print(…)`-ként próbál fordítani. Alapból `use io (print)`.
A SIGINT-et a futás alatt figyelmen kívül hagyja (a gyermek alapértelmezést kap). Profil: safe.
Ismert: a korábbi utasítások mellékhatásai megismétlődnek; a hibaüzenet sorszáma a generált
forrásé (`.forras` mutatja).
Ezen a gépen a teljes jellemzőkészlethez `PATH=$PATH:/usr/bin` kell (külső programos tesztek);
az `aurela_linux_x` betűpróbája itt bukik (környezeti, a fordítóhoz nem köthető).
Sorszerkesztő (`src/sorszerk.rs`, függőség nélkül: termios és read(0) extern "C"-vel): nyilak,
előzmények `~/.aurela_elozmeny`-ben (1000 sor), Home / End / Del, Ctrl+A/E/K/U/W/L/P/N, Ctrl+C
eldobja a bevitelt, Tab = 4 szóköz, a blokk sorai előre kitöltött behúzással. Csak terminálon;
csőből a régi sima olvasás. Vigyázat: a stdin zárját (`lines()`) nem szabad tartani, amíg a
szerkesztő olvas (holtpont) – ezért a `sorok` csak csőnél jön létre. Próba: `script -qfc`
pszeudoterminálon (a gép shelljében `PATH=$PATH:/usr/bin` kell a sleep / timeout miatt).

## Sebesség: Aurela vs C++ (terv: ~/.claude/plans/keszits-egy-tervet-hogy-sunny-cerf-of-*.md) – 2026-11-27
0. lépés kész: `meres/cpp/*.cpp` (a 9 mérő idiomatikus C++ párja, a kimenet azonos), `aurela mer --cpp`
(`AURELA_CXX`, `-O3 -march=native`; Aurela/C++ arány + mértani közép), alap: `meres/alap-3.5.txt`.
Háttér ezen a gépen: nxcc, ThinLTO-val – a runtime kis függvényei (pl. `aur_list_at`) beolvadnak.
Első javítás: `aur_unique` gyors ága kicsi, a másolás `aur_unique_masol` (noinline, cold) → szita
−25%, rekord −28%. Mérés (16 mag): feladatok 0,53× (az Aurela gyorsabb a std::async-nál), indulas 0,47×,
lambda / osztas / rekurzio / szoveg ~1,0×; lemaradás: rekord ~6×, szita ~4×, szotar ~2,5×.
Okok: szita – a [bool] elemenként 8 bájt (a C++ `vector<long long>`-gal 108 ms, az Aurela 92 ms: a
kód már gyorsabb, csak az elrendezés más) → bájtos bool-lista kell; rekord – a lista pointereket
tárol (kupacrekordok, nincs vektorizálás) → rekord érték szerint a listában (terv 1.5); szotar: vizsgálandó.
Szótár (2026-11-27): egész kulcsnál identitás-hash (`key ^ key>>32`) + a CPython perturbált
próbálkozása (`map_kov`, mindhárom helyen: map_find, map_rebuild, aur_map_slot) → keresés 67 → 4 ms,
beszúrás 95 → 31 ms; a szotar-mérő 0,89× a C++-hoz (gyorsabb). Rossz mintákon (2^k lépésköz) is ≤ 21 ms.

## 3.6.0: párhuzamos listaműveletek – 2026-11-27
`xs.par_map(f)`, `xs.par_filter(f)`, `xs.par_reduce(init, f)` (f: fn(E,E)->E, asszociatív). Leírás:
`docs/nyelv.md` „Párhuzamos listaműveletek (3.6)”.
- `ListOp::ParMap/ParFilter/ParReduce` (`ListOp::parhuzamos()`), a `TExprKind::ListOp` `site` mezőt
  kapott; a függvény csak lambda / nevesített függvény lehet (typeck `list_op`).
- Ellenőrzés: `src/parhuzamos.rs` → `kepesseg::ellenoriz(.., Cel::Parhuzamos)`. Tilos: ModulAllapot,
  Kiiras, Atiranyitas, Async, Kulso, BPF, FuggvenyErtek, a nem tiszta `Rendszer` (tiszta előtagok:
  `tiszta_rendszer`). Rekurzió itt megengedett (`bejar` kihagyja). A hívási gráfban a Closure / FnRef
  létrehozása is él (`FnChecker::feljegyez`); a ListOp csak nem-literál függvénynél FuggvenyErtek.
  A Builtin-ek neve snake_case lett (`fajl.letezik` a hibaüzenetben).
- Kódgenerátor: `par_op` + `par_ciklus` (szeletfüggvény `@aur.par.N`, lambdánál közvetlen hívás →
  beolvad); futtatókörnyezet: `runtime/par.c` (új réteg, `@aur_par_`): szeletek feladatként az
  ütemezőben (mint a gpu.c CPU-s visszaesése), PAR_MIN = 4096 alatt soros, nworkers×4 szelet.
- `--profil fast`: a driver `fp_osszevonas` a fmul/fadd/fsub/fdiv-et `fast` jelzővel látja el (a
  `contract` egymagában nem ad FMA-t – kipróbálva); a többi profil bitre pontos marad.
- Mérés: `meres/par_mandel`, `meres/par_prim` + `cpp/*.cpp` (1 szál) és `cpp/*.szalak.cpp`
  (std::thread, atomikus darabszámláló – OpenMP / TBB nincs a gépen); `aurela mer --cpp` mindkettőt
  méri. Eredmény: az egyszálú C++-nál 5× (fast: 7×), a kézi std::thread-es C++-szal egyenlő
  (par_prim 1,06×; par_mandel fast-tal 0,96×, max-szal 1,36× – ott az FMA hiányzik).
- Tesztek: `tests/jellemzok/parhuzamos.aur` (7), `tests/hibak/par_*` (8), `examples/parhuzamos.aur`
  (+ examples.rs, 1 és 4 szálon, szivárgás nélkül). 203/203 jellemzőteszt, 17/17 regresszió.
Ismert / nyitott: a szeletben fellépő hiba `vedett` alatt is leállít; `par for` ciklus, automatikus
párhuzamosítás és a bájtos bool-lista / érték szerinti rekordlista (a szita és a rekord mérő) még hátra.

## 3.6.0 folytatás: bájtos bool lista, return-mozgatás – 2026-11-27
- Bool lista: az adat bájttömb (elemenként 0 / 1). `aurela_rt.h`: `aur_bool_lista`, `aur_elemmeret(_tipus)`,
  `aur_le` / `aur_le_ir` – a mag.c általános listafüggvényei (new, push, pop, COW-másolás, kiírás,
  szelet, megfordít, rendez – boolnál számlálással –, keres, töröl, beszúr, egyenlőség) ezekkel.
  `aur_list_at` 8 bájtos marad (fajtavizsgálat nélkül), bool elemhez `aur_list_at_b`; a kódgenerátor
  az elemtípus szerint választ: Index-olvasás (`load_bajt`), írás (`place_addr(.., bool_elem)` +
  `store_bajt`), a soros list_op ciklusa, a lista-literál (`[n x i8]`), `par_ciklus` (bool bemenet i8,
  par_map bool kimenet i8; a par_filter jelzői 64 bitesek). GPU: a `gpu.c` a határon szélesít
  (`gpu_szelesit`) és a bool eredményt a végén tömöríti – a kernel és a CPU-s visszaesés változatlan.
  szita: 91 → 26,5 ms (C++ vector<bool> bitekkel: 22,7 ms → 1,17×). Teszt: `tests/jellemzok/bool_lista.aur`.
- `return x` (helyi hivatkozásos változó): mozgatás – retain nélkül vissza, a hely null, a kilépéskori
  elengedés kihagyja (két atomikus művelet kevesebb). rekord: 25,6 → 10,7 ms (C++: 3,9 → 2,7×).
  A maradék: elemenként a lista COW-ellenőrzése, határellenőrzés, a kupacrekord követése, mezőírásonként
  rc-ellenőrzés, és a C++ SIMD-je – ehhez rekordok érték szerint a listában kellenének (nyitott).
- COW-egyediség előrehozása (`codegen.rs`: `egyedi_jeloltek`, `egyedive`, `Codegen.egyedi`): a csak
  belülről írt (`xs[i] = …`, `p.x = …`, push / pop / ListMut), értékként tovább nem adott (csak Field /
  Index / Len kölcsönzés vagy `return x`) és egészében felül nem írt helyi változó objektuma egyszer
  lesz egyedi – ciklusnál a ciklus előtt, paraméternél a függvény elején (`aur_unique_n`: null-tűrő) –,
  a `place_addr` / `place_unique_object` utána nem ellenőriz. Kizár: `Else` hibaváltozója, bármely
  értékként való előfordulás (argumentum, closure-elkapás, értékadás jobb oldala).
- `return x` mozgatásnál a kilépés a változót kihagyja (`release_locals_kiveve`) – nincs `aur_release(null)`.
- Eredmény: szita 1,03× (a C++ vector<bool> bitekkel), rekord 6,3 ms → 1,59× (a maradék elemenként
  határellenőrzés + pointerkövetés + egy rc-ellenőrzés; az LLVM nem emeli ki, mert a ritka másoló
  ág átlátszatlan hívás). Teszt: `tests/jellemzok/cow_elorehozas.aur` (8, megosztási esetek).
Nyitott: rekord érték szerint a listában (menekülés-elemzés kellene a paraméterekre), TBAA.
- Lapos rekord lista (K_INLINE = 6): csupa szám / bool mezős, nem enum-változat, nem packed rekord
  (`codegen.rs: lapos_rekord`) listája az elemeket teljes rekordobjektumként (fejléc rc = 1 + mezők)
  tárolja a lista adatában. Listatípus: `@aur.listatype.<R>` = {AUR_LIST, "lista", 1, field_names =
  az elem rekordtípusa, [K_INLINE]}; `aur_inline_tipus`, `aur_elemmeret` = 16 + 8·mezőszám.
  Futtatókörnyezet: push / beszur másol + elenged, pop / `aur_lista_kimasol` másolatot ad,
  `aur_rekord_vissza` (elem ← rekord), `aur_lista_laposit` (pointerlista → inline; a map_values /
  map_keys után), `aur_lista_dobozol` (inline → pointerlista; a par.c és a gpu.c bemenetén),
  `aur_list_hatar` (a beolvasztott indexelés hibaága). Kódgenerátor: `inline_elem_cim` (határ +
  cím az IR-ben, fordításkori elemmérettel), `ps[i].x` kölcsönzött cím (csak a Field ágában – az
  `expr_borrowed` szándékosan nem, mert az RtCall-ok megtarthatják az argumentumot), értékként
  olvasás = `aur_rekord_masolat`, `place_addr` az elem címét ideiglenes helyre teszi, `ps[i] = r`
  = `aur_rekord_vissza`, statikus literál inline elemekkel, a soros list_op másolatot ad a closure-nek.
  `ps[i] = f(ps[i])`: `helyben_modosito` (menekülés-elemzés: a paraméter csak kölcsönzött, nincs
  felülírva, minden return = a paraméter, nem async) → klón `@aur.<f>.helyben<k>` (a paraméter
  egyedi, nincs ellenőrzés; az eredmény maga az elem, nincs visszaírás); különben másolat be,
  `aur_rekord_vissza` ki.
- TBAA: saját gyökér (!8999), `lista-fej` (csak az `inline_elem_cim` len / data olvasása) és
  `double` (load_slot / store_slot minden double-je) – így az LLVM a mezőírások mellett kiemeli a
  lista hosszát / adatát, és a határellenőrzés eltűnik. rekord: 6,3 → 4,6 ms (C++ 3,9 → 1,19×).
  Teszt: `tests/jellemzok/lapos_rekord_lista.aur` (10). Az X-próba (`aurela_linux_x`) csak a már
  ismert betűhibán bukik.
