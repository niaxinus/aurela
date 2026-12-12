# Aurela 4.0.0 – a fordító C++-ban (2026-12-11)

**Állapot:** a 3.5.0 (Cargo: 3.6.0) Rust-fordító teljes másolata + az elrendezés átállítva; a C++ port (`src/fordito/`)
részben készült: kész az `error`, `token`, `ast`, `box`, `utf8`, `lexer`, `bitops`, `parser`, `loader`, `fuggoseg`, `proc`, `tast`, `kepesseg`, `gpu` (ellenőrző + SPIR-V-IR kibocsátó: `gpu_emit.cpp`, a `gpu.ll` bájtra egyezik), `codegen` (CPU-rész: a `tests/egyseg/codegen_teszt.cpp` IR-je bájtra egyezik a 3.5-ös `ir` kimenetével: 36/36 példa, regressziós belépő, GPU- / BPF-táblás nélkül), `typeck` (g++ tisztán fordul; `tests/egyseg/lexer_teszt.cpp` zöld; `tests/egyseg/parser_teszt.cpp`: mind a 282 érvényes .aur lefut, a 18 szintaktikai hibaüzenet egyezik a `tests/hibak`-kal). `tests/egyseg/loader_teszt.cpp`: mind a 19 betöltési/szintaktikai hibaüzenet bájtra egyezik a 3.5-ös fordítóéval. `tests/egyseg/typeck_teszt.cpp`: mind a 193 `tests/hibak` üzenet bájtra egyezik a 3.5-ös fordítóéval, a 40 jellemzőteszt, 18 példa és a regresszió main.aur-jai hibátlanul átmennek. `bpf` (`bpf.cpp`: IR, ELF-olvasó, tábla – az IR és a beágyazott tábla bájtra egyezik), `driver`, `main` (build, run, ir, teszt, doksi, bevezeto, uj, frissit, --verzio), `doksi`, `teszt`, `embed` (`.incbin`) kész: `build.sh` → `build/aurela`, `aurela teszt tests/jellemzok` 228/228 zöld, a `run` / `build` működik. Kész még: `formazo` (fmt), `mer`, `repl` + `sorszerk`, `lsp` – az `fmt --ellenoriz`, a REPL és az LSP kimenete bájtra egyezik a `tools/referencia/aurela-3.5.0`-éval. Teljes IR-összevetés (`tools/ir_osszevet.py`): 487 .aur fájlon (példák, mérők, regresszió, jellemző- és hibateszt) a `ir` stdout / stderr / kilépési kód bájtra egyezik a referenciával; `aurela teszt tests/jellemzok` 228/228 1 és több szálon; `test.sh` átírva. A `/root/.local/bin/aurela` symlink 2026-12-11 óta a `build/aurela`-ra mutat (a régi cél: `12-aurela-programnyelv.3.5.0/target/release/aurela`). Referencia: `archive/3.5.0-rust/*.rs` (a port forrása), `tools/referencia/aurela-3.5.0`
(a kimenet-összevetéshez), `tests/regi-rust/` (a régi cargo-tesztek). Terv: `~/.claude/plans/tervezd-meg-az-aurela-*.md`.
A lenti, régi (3.5-ös) szöveg útvonalai átalakultak: `src/*.rs` → `src/fordito/*.cpp`, `runtime/` → `src/runtime/`,
`regresszio/ meres/ editors/` → `tools/`. Ha valami hiányzik vagy hibás, itt kell újraírni.

---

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
  program lefordul, és a 64 meglévő belépési pont (regresszió, példák, mérés) IR-je
  bájtra azonos a 3.1.0-éval (a két új deklarációs sort leszámítva).
Vigyázat ezen a gépen: az `aurela fmt` argumentum nélkül a teljes könyvtárat formázza és írja –
ellenőrzéshez `aurela fmt --ellenoriz <út>`. A `regresszio/kimenet.sh` itt nem fut (nincs `cmp`,
`md5sum`); a kimenet-összevetés helyett IR-összevetés készült (`git hash-object`).
Ismert: az atom kiírása önállóan a név (mint az Elixir `IO.puts`), ami szándékos; `when` / `cond`
környezetfüggő; az ennes-minta csak a `match`-ben (a `:=` szétbontásban nem).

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
  Teszt: `tests/jellemzok/lapos_rekord_lista.aur` (10).

