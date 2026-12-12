# Az Aurela nyelv – specifikáció (élő dokumentum)

> Állapot: **3.6.0** (3.6: párhuzamos listaműveletek `par_map` / `par_filter` / `par_reduce`; 3.5.1: interaktív mód – `aurela` argumentum nélkül; a 3.0 – Aurela Linux 1.0 – után; 3.1: átirányítás `>`, `>>`, `<`, `2>`
> a bash mintájára; 3.5: atomok `:ok`, ennes-minta és őrfeltétel (`when`) a `match`-ben, `cond`,
> `|>` pipe – az Elixir mintájára –, és hagyományos, C++-szerű aszinkron végrehajtás
> `async(f, …)` / `t.get()`, lásd: Atomok, Elixirből átvett elemek, Hagyományos aszinkron
> végrehajtás). Ami itt nem szerepel, az nincs
> implementálva; a későbbre halasztott kérdések a leírás végén. Kezdőknek: `aurela bevezeto`
> (`docs/bevezeto.md`) – egy óra alatt egy tesztelt programig.

## Célok
- több paradigma (procedurális és funkcionális elemek), **modulorientált** (osztályok helyett modulok)
- natív futás: a fordító LLVM IR-t generál, ebből az nxcc (vagy clang) készít hardverre hangolt
  binárist (`--profil safe|max|fast|size|debug`, `--hordozhato`, `--vedett`, `--statikus`);
  a `fast` a C/C++ `-ffast-math` megfelelője (FMA, átrendezés – a lebegőpontos eredmény
  eltérhet, és NaN / végtelen nem várható), a többi profil bitre pontos és processzorfüggetlen
- behúzás alapú blokkok (Pythonból), **kettőspont nélkül**
- statikus típusok típuskikövetkeztetéssel, memóriakezelés referenciaszámlálással (ARC),
  értékszemantika (copy-on-write)
- aszinkron működés feladatokkal (`async fn`, `await`), callbackekkel és csatornákkal
- egy nyelv több célra: ugyanaz a kód natívan, a GPU-n (`gpu.map`) és a Linux kernelben (BPF)
- rendszerprogramozás: statikus binárisok, rendszerhívások, jelzések – az Aurela Linux
  felhasználói tere ebben a nyelvben készült

## Fájlok
- kiterjesztés: `.aur`, kódolás: UTF-8
- megjegyzés: `#`-tól a sor végéig

## Blokkok és behúzás
- egy blokkot a fejsor (pl. `fn`, `if`, `while`) utáni, mélyebben behúzott sorok alkotják
- csak szóköz használható; tabulátor hibát ad
- a blokk akkor ér véget, ha a behúzás visszatér egy korábbi szintre; köztes szintre nem lehet visszalépni
- zárójelen belül a sortörés nem számít (hosszú argumentumlista több sorba törhető)
- üres és csak megjegyzést tartalmazó sorok behúzása nem számít

## Fájl felépítése
```
module <név>              # opcionális, a fájl első sora
use <modul> ...           # importok, csak a fájl elején
                          # modulszintű elemek, tetszőleges sorrendben:
[pub] record Nev ...      #   rekordtípus ([pub] packed record: kötött elrendezésű)
[pub] enum Nev ...        #   felsorolt típus
[pub] const NEV = ...     #   konstans
nev := ...                #   modulváltozó (mindig privát)
init ...                  #   a modul inicializálása (legfeljebb egy)
[pub] fn ...              #   függvény (async fn: feladatot indít; @bpf("…") fn: BPF-program)
test "név" ...            #   tesztblokk (csak az `aurela teszt` fordítja le)
```
`unsafe module <név>`: a modulban `extern` C-függvény és nyers mutató is állhat (lásd: Külső (C)
függvények).
Belépési pont: a fő fájl `fn main()` függvénye (paraméter és visszatérési típus nélkül).

## Modulok
Az Aurela **modulorientált**: osztályok helyett a modul a tokozás egysége. Egy modulnak
lehet nyilvános felülete (`pub` függvények és konstansok) és rejtett belső állapota
(modulváltozók), amit csak a saját függvényei érnek el.

### Egy fájl = egy modul
- a modul neve a fájl útvonalából adódik, a **fő fájl könyvtárához** képest:
  `matek.aur` → `matek`, `geo/vektor.aur` → `geo.vektor`
- a `module név` sor elhagyható; ha ott van, egyeznie kell a fájlnévvel
  (a fő fájlban `module main` is írható)
- beépített modulok: `io`, `ido`, `fajl`, `math`, `gpu`, `bit`, `rendszer`, `terminal`, `memoria`,
  `bpf`, `halo` (nincs mögöttük fájl). Egy azonos nevű **saját modul** (fájl a keresési úton)
  elfedi a beépítettet – így a 2.0-s programok saját `halo` modulja az övék marad; egy önálló
  program (`module main`) nem fed el
- körkörös import nem megengedett (`a` → `b` → `a` hiba)

### Keresési utak és aurela.toml
A modul fájlját a fordító sorban keresi: a fő fájl könyvtárában, az `aurela.toml` `utak` listájának
könyvtáraiban, végül az `AURELA_UT` környezeti változó (kettősponttal elválasztott) könyvtáraiban.
Az `aurela.toml` a fő fájl könyvtárában vagy egy szülőkönyvtárában áll, az utak hozzá képest
értendők:
```
# aurela-linux/aurela.toml
utak = ["konyvtar", "eszkozok"]
```

**Függőségek**: a `[fuggosegek]` szakasz könyvtárai is a keresési útba kerülnek (a bennük lévő
modulok `use nev`-vel érhetők el), a saját `aurela.toml`-jukkal együtt (tranzitívan):
```
[fuggosegek]
json = { ut = "../json" }                                      # helyi könyvtár
kivonat = { git = "https://example.org/kivonat.git" }          # az alapértelmezett ág feje
ed25519 = { git = "https://example.org/ed25519.git", ref = "v1.2" }   # ág, címke vagy commit
```
- a git-függőség a gyorsítótárba kerül (`$AURELA_GYORSITOTAR`, különben `~/.cache/aurela`): egy
  tükör-tárolóba, és a használt commit egy csak olvasott pillanatképbe
- a feloldott commit az `aurela.toml` mellé, az **`aurela.lock`**-ba íródik; a további fordítások
  ezt használják (hálózat nélkül, ha már a gyorsítótárban van), akkor is, ha a tárolóban újabb
  commit jelent meg. Az `aurela frissit [könyvtár]` oldja fel újra az ágakat és címkéket. Az
  `aurela.lock` verziókezelésbe való, így mindenki ugyanazt a változatot fordítja
- a `ref` megváltoztatása vagy egy új függőség a következő fordításkor oldódik fel
- további kulcsok: `nev`, `verzio`, `leiras` (a fordító nem használja); ismeretlen kulcs hiba

### Import
```
use matek                  # matek.gyok(2.0), matek.PI
use geo.vektor             # vektor.hossz(...)   – az utolsó névtag a hivatkozási név
use geo.vektor as v        # v.hossz(...)
use matek (gyok, PI)       # gyok(2.0), PI – és továbbra is matek.gyok(...)
use io (print)             # print(...) az io.print(...) mellett
```
- a minősített név (`modul.nev`) mindig elérhető, a zárójelben felsoroltak előtag nélkül is
- csak `pub` elem importálható és érhető el kívülről

### Láthatóság
| elem | alapértelmezés | kívülről |
|---|---|---|
| `fn` | privát | `pub fn` |
| `const` | privát | `pub const` – csak olvasható |
| modulváltozó (`x := ...`) | privát | soha – csak a modul függvényein át |

### Konstansok és modulváltozók
```
pub const MAX = 1000
const FELE: float = float(MAX) / 2.0
szam := 0                    # privát állapot

pub fn novel() -> int
    szam = szam + 1
    return szam
```
- kezdőértékük fordításkor kiszámolható kifejezés: literál, korábbi konstans
  (sajátból vagy importált modulból), operátorok, `int(...)`/`float(...)`,
  lista- és rekordliterál (pl. `pub const ORIGO = Pont(x: 0.0, y: 0.0)`, `nevek: [string] = []`),
  nevesített függvény (`const ALAP = naplo`); lambda nem
- konstans csak a definíciója után használható (a fájlban lejjebb lévőre nem lehet hivatkozni)
- konstans nem írható felül; a modulváltozó a saját modul függvényeiből írható

Futásidőben előálló kezdőértékhez a modul **init blokkja** való:
```
naplo_ut := ""
alapok: [string] = []

init
    naplo_ut = rendszer.kornyezet("NAPLO")
    szoveg := try await fajl.olvas("/etc/alapok")
    alapok = szoveg.darabol("\n")
```
- modulonként legfeljebb egy; a `main` (tesztelésnél a tesztek) előtt fut, a modulok betöltési
  sorrendjében: egy modul init blokkja a függőségei után, az őt importálóké előtt
- a `main`-hez hasonlóan `await` és `try` is állhat benne; a `try` hibája leállítja a programot
  a sor megnevezésével (kezelhető hibát `else`-szel érdemes helyben kezelni)
- az `init` környezetfüggő szó: csak modulszinten, egymagában a sorban jelent init blokkot

### Nevek ütközése
- egy modulon belül minden modulszintű név egyedi (függvény, konstans, modulváltozó, import)
- helyi változó nem árnyékolhat modulszintű nevet
- kulcsszavak (névként nem használhatók): `enum`, `match` és a többi (`fn`, `if`, `record` …)
- foglalt nevek: `int`, `float`, `bool`, `string`, `u8` … `u64`, `i8` … `i32`, `f32`, `len`, `Task`, `hiba`; beépített modulok: `io`, `ido`, `fajl`, `math`, `gpu`, `bit`, `rendszer`, `terminal`, `memoria`
- az `enum`, a `match` és az `extern` a 3.0 későbbi lépéseiben kulcsszó lesz: aki ma névként használja
  őket, a fordítótól figyelmeztetést kap (a program ettől még lefordul)

## Típusok
| típus | leírás | literál / létrehozás |
|---|---|---|
| `int` | 64 bites előjeles egész | `42`, `1_000_000`, `0xFF`, `0b1010`, `0o17` |
| `float` | 64 bites lebegőpontos (double) | `3.14`, `1e9`, `2.5e-3` |
| `u8` `u16` `u32` `u64` | fix szélességű előjel nélküli egész | `x: u8 = 255` (a literál a várt típust veszi fel) |
| `i8` `i16` `i32` | fix szélességű előjeles egész | `y: i16 = -300` |
| `f32` | 32 bites lebegőpontos | `z: f32 = 0.1` |
| `bajtok` | bájtsor (elemenként egy `u8`) | `bajtok("szöveg")`, `bajtok([1, 2, 255])`, `bajtok(16)` |
| `bool` | logikai érték | `true`, `false` |
| `string` | változtathatatlan szöveg (UTF-8) | `"szia\n"`; escape: `\n \t \r \e` (ESC) `\0 \\ \"`, `\x1b` (ASCII-kód, legfeljebb 7F), `\u{e9}` (Unicode) |
| `atom` | név, amelynek az értéke önmaga (3.5, Elixir) | `:ok`, `:hiba`, `atom("ok")` |
| `[T]` | lista T típusú elemekkel | `[1, 2, 3]`, `[]` |
| `{K: V}` | szótár (K: `int`, `string`, `bool` vagy `atom`) | `{"a": 1}`, `{:a: 1}`, `{}` |
| rekord | saját típus név szerinti mezőkkel | `Pont(x: 1.0, y: 2.0)` |
| `fn(T, U) -> R` | függvényérték (closure); `fn(T)` ha nincs visszatérési érték | `x => x * 2`, `duplaz` |
| `Task[T]` | háttérben futó feladat T eredménnyel; `Task` ha nincs eredmény | `async fn` hívása, `async(f, …)` |
| `T!` | T érték vagy hiba; `!` ha csak hiba lehet | `5`, `hiba("...")` |

### Fix szélességű számok
Hálózati fejlécekhez, bináris fájlokhoz, rendszerhívásokhoz. Az `int` és a `float` marad az
alapértelmezés.
```
hossz: u16 = 1500
cim: u32 = 0xC0A8_0001
x := hossz + 20          # a literál a másik oldal típusát kapja: u16
n := int(hossz) * 1000   # átváltás csak kiírva
b := u8(n % 256)         # tartományon kívüli érték: futásidejű hiba
h: u32 = 0x9E3779B9
h = h *% 31 +% 7         # körbeforduló műveletek: +% -% *%
```
- a túlcsordulás (`+ - * /` és a negálás) **minden profilban futásidejű hiba** a sor számával;
  körbefordulni a `+%`, `-%`, `*%` műveletekkel lehet (ezek az `int`-re is használhatók)
- különböző számtípusok nem keverhetők; a literál a várt vagy a másik oldal típusát veszi fel,
  és fordítási hiba, ha nem fér el benne (`x: u8 = 256`)
- átváltás: `u8(x)` … `i32(x)`, `f32(x)`, `int(x)`, `float(x)` bármely számtípusból; ha az érték
  nem fér el a céltípusban, futásidejű hiba (lebegőpontosból nulla felé csonkít, a NaN hiba);
  konstans kifejezésben fordítási hiba
- előjel nélküli típus nem negálható; az összehasonlítás az előjel szerint történik
- az osztás és a maradék nulla felé kerekít; nullával osztás futásidejű hiba
- az `f32` minden művelet után 32 bitre kerekít, és a legrövidebb visszaolvasható alakban íródik ki
  (`0.1`); `float(x)`-ként a valódi értéke látszik (`0.100000001490116`)
- a 2⁶³ fölötti `u64` értékek hexadecimálisan írhatók (`0xFFFF_FFFF_FFFF_FFFF`); a tízes
  számrendszerbeli literál legfeljebb 2⁶³ - 1
- lista, rekord, szótár (kulcsként is) tárolhatja őket; a GPU-n még nem használhatók
- a `bit` modul az `int`-en dolgozik: `bit.es(int(a), 0xFF)`

### Bájtsor (bajtok)
Bináris adatokhoz: fájlok, hálózati csomagok, titkosítás. Elemenként egy bájtot foglal (a `[int]`
nyolcat), és értékszemantikájú, mint a lista (copy-on-write).
```
b := bajtok(4)                 # négy nulla bájt; bajtok() üres, bajtok("árvíz") UTF-8, bajtok(xs) listából
b[0] = 0x45                    # az elem u8
b.push(255)
b.hozzafuz(bajtok("ok"))       # helyben; b + c új bájtsort ad
hossz := b.u16_be(2)           # u16 a 2. helytől, nagy végű (hálózati) sorrendben
s := try fej.szoveg()          # string! – érvénytelen UTF-8: hiba a hellyel
adat := try await fajl.olvas_nyers("kep.png")
```
| művelet | eredmény |
|---|---|
| `b[i]`, `b[i] = x` | `u8`; határon kívül futásidejű hiba |
| `len(b)`, `b.push(x)`, `b.pop()`, `b.hozzafuz(c)` | a `push` / `pop` / `hozzafuz` csak változóban vagy mezőben tárolt bájtsoron |
| `b + c`, `b == c`, `for x in b`, `for i, x in b` | összefűzés, mély egyenlőség, bejárás (`u8` elemekkel) |
| `b.szelet(a, z)` | `bajtok` – [a, z), a határokhoz igazítva |
| `b.szoveg()` | `string!` – UTF-8 szövegként |
| `b.lista()`, `b.hex()`, `b.keres(c)` | `[u8]`, kisbetűs hexadecimális szöveg, az első előfordulás helye vagy -1 |
| `b.u16_be(i)`, `u16_le`, `u32_be`, `u32_le`, `u64_be`, `u64_le` | fix szélességű szám az i. helytől, nagy / kis végű sorrendben; ha nem fér el: futásidejű hiba |

A `bajtok` nem foglalt szó: ha a modulban van ilyen nevű függvény vagy rekord, az a név jelentése.

**Szigorú típusok:**
- nincs automatikus átváltás: `1 + 2.5` hiba, helyette `float(1) + 2.5`
- átváltások: `float(int)`, `int(float)` (nulla felé csonkít), `int(bool)` (0/1),
  `string(x)` (bármiből, pl. `string([1, 2])` → `"[1, 2]"`)
- az `if` és `while` feltétele csak `bool` lehet (`if x != 0`, nem `if x`)

### Kötött elrendezésű rekord (packed record)
```
packed record Ipv4Fej          # a mezők sorrendje és mérete rögzített, hálózati bájtsorrend
    verzio_ihl: u8
    tos: u8
    hossz: u16
    # ...
    forras: u32
    cel: u32

fej := try Ipv4Fej.olvas(adat, 14)     # bajtok és eltolás → Ipv4Fej! (hiba, ha nem fér bele)
n := Ipv4Fej.meret()                   # 20
```
- csak fix szélességű egész mezői lehetnek (`u8` … `u64`, `i8` … `i32`); a `packed` környezetfüggő
  szó, csak a `record` előtt
- a mezők egymás után, kitöltés nélkül, nagy végű (hálózati) sorrendben állnak; az előjeles mezők
  kettes komplemensben
- egyébként közönséges rekord: létrehozható (`Ipv4Fej(tos: 0, …)`), mezői olvashatók, kiírható
- ugyanez a leírás olvas a BPF-programban a csomagból: `Ipv4Fej.olvas(cs, 14)` (lásd: BPF)

## Ciklusok
```
for x in xs                 # lista elemei
for i, x in xs              # index és elem
for ch in "szöveg"          # karakterek
for k, v in szotar          # kulcs és érték
for i in 0..10              # 0, 1, ..., 9 (felül nyílt tartomány)
while feltetel
    if ...
        break               # kilépés a legbelső ciklusból
    continue                # a következő kör
```

## Hibakezelés
A hibát adható művelet típusa `T!` („T vagy hiba”); a hiba egy szöveges üzenet.
```
fn port(s: string) -> int!
    n := try s.levag().egesz()          # hiba esetén továbbadja a hívónak
    if n < 1 or n > 65535
        return hiba("érvénytelen port: " + string(n))
    return n                            # a sima érték sikeres T!-ként megy vissza

fn main()
    p := port("8080") else e => 80      # helyben kezelés tartalékértékkel
    q := port(sor) else e =>
        print("hiba: " + e)
        return                          # vagy break / continue, vagy az utolsó sor a tartalékérték
    port("x") else e => print(e)        # utasításként: az érték eldobódik
```
- `try kif`: hiba esetén a függvény ugyanazzal a hibával visszatér; csak `T!` (vagy `!`)
  visszatérési típusú függvényben – vagy a `main`-ben, ahol a hiba a sor számával leállítja a programot
- `kif else e => ...`: helyben kezelés; az `e` a hibaüzenet (elhagyható: `else => ...`)
- a `try` és az `else` csak az utasítás legkülső kifejezése lehet (`x := try f()`, `return try f()`)
- `-> !` függvény: nincs értéke, csak hibája lehet; a végére érve sikeres
- egy `T!` értéket nem lehet csendben eldobni: utasításként fordítási hiba
- kiírva: `ok(5)` vagy `hiba("...")`

### Összetett hibatípusok
A `T!E` (és a `!E`) hibája nem szöveg, hanem egy `E` típusú érték – jellemzően felsorolt típus,
így a hívó a hiba fajtája szerint ágazhat el:
```
enum PortHiba
    NemSzam(string)
    Tartomanyon(int)

fn port(s: string) -> int!PortHiba
    n := s.egesz() else =>
        return hiba(PortHiba.NemSzam(s))
    if n < 1 or n > 65535
        return hiba(PortHiba.Tartomanyon(n))
    return n

p := port(sor) else e =>
    match e
        NemSzam(_) => 80
        Tartomanyon(n) => 443
```
- a `try` csak azonos hibatípust ad tovább; másikra: `… else e => return hiba(Masik.X(e))`
- az `else e =>` ágban `e` a hiba típusát kapja; a `main`-ben a kezeletlen hiba kiírt alakja pl. `Tartomanyon(70000)`
- a hiba típusa felsorolt típus, rekord vagy szöveg lehet; a `rendszer.vedett` szöveges hibájú függvényt vár

### Felsorolt típusok és mintaillesztés
```
enum Dontes
    Atenged
    Eldob
    Naploz(ok: int, szoveg: string)      # adatmezők névvel …
    Hiba(string)                         # … vagy csak típussal

fn leiras(d: Dontes) -> string
    match d
        Atenged => return "átengedve"
        Eldob | Hiba(_) => return "eldobva"
        Naploz(ok, sz) =>
            return "naplózva: " + string(ok) + " " + sz

d := Dontes.Naploz(7, "x")             # vagy Dontes.Naploz(ok: 7, szoveg: "x")
e := Dontes.Atenged                     # adatmező nélkül zárójel sem kell
```
- a változat létrehozása `Enum.Valtozat`, más modulból `modul.Enum.Valtozat`; a mintában elég a
  változat neve; `pub enum` esetén a típus kívülről is használható
- `match` felsorolt típuson, egész számon, szövegen és logikai értéken: a minta változat (a mezőit
  nevekhez köti, `_`: eldobva), literál, `_` (minden más), vagy ezek `|`-vel
- a match **teljes kell legyen**: a ki nem fedett változatokat a fordító megnevezi; literáloknál `_` ág kell
- az ág törzse az `=>` után egy utasítás, vagy (sorvége után) behúzott blokk
- egyenlőség (`==`) mélyen, kiírva `Naploz(ok: 7, szoveg: "x")`; a pont-szintaxis a felsorolt típus
  moduljában is keres (`d.leiras()`)

### Többértékű visszatérés (ennes)
```
fn oszt(a: int, b: int) -> (int, int)
    return (a / b, a % b)

(hanyados, maradek) := oszt(17, 5)
(_, csak_maradek) := oszt(17, 5)
t := (1, "a")                           # ennes értékként is: ==, kiírva (1, "a")
```

### Atomok (3.5)
Az Elixir mintájára az **atom** olyan név, amelynek az értéke önmaga: `:ok` egyszerűen `:ok`.
Állapotok, eredményfajták, címkék jelölésére való – szöveg helyett, elgépelésre érzékeny
összehasonlítás nélkül, felsorolt típus deklarálása nélkül.
```
allapot := :kesz                      # típusa: atom
const OK = :ok                        # konstans is lehet
fn oszt(a: int, b: int) -> (atom, int)
    if b == 0
        return (:hiba, 0)             # az Elixir {:error, …} / {:ok, …} stílusa
    return (:ok, a / b)

m := {:alma: 1, :korte: 2}            # szótárkulcs
xs := [:c, :a, :b].rendez()           # [:a, :b, :c] (név szerint)
a := atom("ok")                       # szövegből: a == :ok
s := string(:ok)                      # "ok"; $"{:ok}" is "ok"
```
- nyílt típus: minden `:név` az `atom` típusba tartozik (nincs előre felsorolva); a név betűvel
  vagy `_`-sal kezdődik, utána betű, számjegy, `_`
- `==` / `!=` név szerint, `< <= > >=` ábécérendben; szótárkulcs, listaelem, ennes eleme lehet;
  a `match` illeszti (lásd lent); a `Kulcs` és a `Rendezheto` megkötésnek megfelel
- kiírva önállóan a neve (`print(:ok)` → `ok`, mint az Elixir `IO.puts`-a), listában, ennesben
  és szótárban kettősponttal: `[:ok, :hiba]`, `(:ok, 5)`, `{:a: 1}`
- `atom("név")` futásidőben készít atomot (nevenként egyszer, nem szabadul fel – mint az
  Elixirben); az `atom` környezetfüggő név: saját `atom` függvény vagy rekord elfedi
- a GPU-n és a BPF-ben nem használható
- a `:` akkor kezd atomot, ha előtte nem név, literál vagy záró zárójel áll – a típusjelölés
  (`x: int`, `x:int`), a szótárelem (`{k: v}`) és a névvel adott argumentum (`f(x: 1)`)
  kettőspontja így változatlan; `{:a: 1}` egy atomkulcs és egy kettőspont

### Elixirből átvett elemek (3.5): ennes-minta, `when`, `cond`, `|>`
**Ennes-minta és őrfeltétel** a `match`-ben:
```
fn leir(r: (atom, int)) -> string
    match r
        (:ok, 0) => return "elfogyott"
        (:ok, db) when db < 5 => return $"kevés ({db} db)"
        (:ok, db) => return $"van ({db} db)"
        (:hiba, _) => return "hiba"
        _ => return "ismeretlen"

match n
    0 => print("nulla")
    k when k < 0 => print("negatív")      # puszta név: kötés (nem felsorolt értéknél)
    _ => print("pozitív")
```
- a `match` atomon és ennesen is működik; az ennes-minta elemei: literál, atom, `_`, név
  (kötés), felsorolt változat (`(Kor(r), "nagy")`), beágyazott ennes
- az ennesben a puszta név változat, ha az elem felsorolt típusú és van ilyen változata;
  különben a nevet köti; egy név egy mintában csak egyszer szerepelhet
- `minta when feltétel =>`: az ág csak akkor fut, ha a feltétel (a kötött nevekkel) igaz;
  különben a következő ágakat próbálja. A `when` csak itt kulcsszó
- teljesség: atomnál és ennesnél `_` ág (vagy csak kötésekből álló ennes) kell; az
  őrfeltételes ág a teljességbe nem számít bele
- a `|`-vel összekapcsolt minták nem köthetnek nevet

**cond** – az első igaz feltételű ág fut (if / elif lánc helyett):
```
fn kategoria(ar: int) -> atom
    cond
        ar < 500 => return :olcso
        ar < 5000 => return :kozepes
        _ => return :draga              # vagy: true =>
```
- az ág törzse egy utasítás vagy (sorvége után) behúzott blokk; a `_` / `true` ág az utolsó;
  ha nincs ilyen és egyik feltétel sem igaz, semmi sem fut
- a `cond` csak utasítás elején, behúzott ágakkal kulcsszó (máshol közönséges név)

**Pipe** (`|>`): a bal oldal a jobb oldali hívás első argumentuma lesz:
```
osszeg := termekek |> filter(draga) |> map(t => t.ar) |> reduce(0, (a, b) => a + b)
# ugyanaz: reduce(map(filter(termekek, draga), …), 0, …)
n := 5 |> duplaz() |> osszead(1)         # osszead(duplaz(5), 1)
d := p |> geo.hossz2                      # geo.hossz2(p) – zárójel nélkül is
```
- `x |> f(a)` a pont-szintaxis szerint oldódik fel (`x.f(a)`): beépített metódus (`rendez`,
  `map`, `filter` …) és saját függvény is lehet; `x |> modul.f(a)` = `modul.f(x, a)`
- erősebb az összehasonlításnál, gyengébb az összeadásnál: `a + 1 |> f()` = `f(a + 1)`
- a jobb oldalon függvényhívás vagy függvénynév állhat (lambda nem)

### Szövegbe ágyazott kifejezés
```
p := 8080
s := $"port: {p}, kétszer: {p * 2}"     # "port: 8080, kétszer: 16160"
k := $"kapcsos: {{ és }}"               # a {{ és a }} kapcsos zárójelet ír
```
A `$"…"` szövegben a `{…}` közötti kifejezés értéke `string(…)`-gel kerül a helyére. A sima
`"…"` szöveg változatlan (benne a `{` közönséges karakter).

### Rekordok
```
pub record Pont
    x: float
    y: float

p := Pont(x: 1.0, y: 2.0)    # minden mezőt név szerint, pontosan egyszer
p.x = p.x + 1.0
```
- a rekord modulszintű elem; `pub record` esetén más modulból is használható
  (`geo.Pont(...)`, típusként `geo.Pont`, vagy `use geo (Pont)`), a mezői ekkor kívülről is elérhetők
- a mezők sorrendje a létrehozásnál tetszőleges

### Listák
```
xs := [1, 2, 3]
nevek: [string] = []         # üres listánál a típust a környezet adja meg
xs.push(4)                   # hozzáfűzés
utolso := xs.pop()           # utolsó elem kivétele
xs[0] = 10                   # elem írása
n := len(xs)                 # vagy xs.len()
```
- indexelés 0-tól; határon kívüli index futásidejű hibát ad (sor számával)
- a `push` / `pop` csak változóban vagy mezőben tárolt listán hívható

### Stringek
A hossz és az index **karakterben** értendő (UTF-8), így az ékezetes szöveg is helyesen működik.
```
s := "árvíz"
len(s)               # 5      (s.bajtok() == 7)
s[0]                 # "á"    (1 karakteres string)
s.szelet(1, 3)       # "rv"   ([a, b) tartomány, a határok a szöveghez igazodnak)
for ch in s          # karakterenként
```
| metódus | eredmény |
|---|---|
| `+`, `==`, `<` ... | összefűzés, összehasonlítás (kódpont szerinti sorrend) |
| `s.keres(m)` | az első előfordulás karakterindexe, vagy -1 |
| `s.tartalmaz(m)`, `s.kezdodik(m)`, `s.vegzodik(m)` | `bool` |
| `s.darabol(elv)` | `[string]`; üres elválasztóval a szóközök mentén |
| `s.csere(mit, mire)` | minden előfordulás cseréje |
| `s.nagybetus()`, `s.kisbetus()` | ékezetes betűkre is |
| `s.levag()` | a széleken lévő szóközök nélkül |
| `s.ismetel(n)`, `s.karakterek()` | `string`, `[string]` |
| `s.egesz()`, `s.tort()` | `int!`, `float!` – szöveg számmá alakítása |

A string nem módosítható (`s[0] = ...` hiba).

### További listafüggvények
| metódus | eredmény |
|---|---|
| `xs.rendez()` | növekvő sorrendű új lista (int, float, bool, string elemekkel) |
| `xs.megfordit()`, `xs.szelet(a, b)` | új lista |
| `xs.tartalmaz(x)`, `xs.keres(x)` | `bool`, index vagy -1 |
| `xs.osszefuz(elv)` | stringlista összefűzése |
| `xs.torol(i)`, `xs.beszur(i, x)` | helyben módosít |

### Szótárak
```
korok: {string: int} = {}
korok["Anna"] = 31           # beszúrás / felülírás
korok["Anna"]                # olvasás – hiányzó kulcs: futásidejű hiba
korok.van("Béla")            # bool
korok.kap("Béla", 0)         # érték vagy alapérték
korok.torol("Anna")
korok.kulcsok(), korok.ertekek(), len(korok)
for nev in korok             # kulcsok
for nev, kor in korok        # kulcs-érték párok
```
- a bejárás és a kiírás a **beszúrás sorrendjében** történik
- értékszemantika, mint a listáknál (copy-on-write)

### Egyenlőség
Az `==` / `!=` bármely két azonos típusú értékre működik, listákra és rekordokra mélyen
(elemenként / mezőnként).

### Értékszemantika
Minden érték – a lista és a rekord is – **érték**: értékadás és paraméterátadás után a két
példány egymástól független.
```
a := Pont(x: 1.0, y: 1.0)
b := a
b.x = 99.0
io.print(a.x)    # 1.0
```
A háttérben ez olcsó: az objektumok referenciaszámláltak (ARC), és csak akkor másolódnak,
ha egy megosztott példányt módosítanál (copy-on-write). Szemétgyűjtő nincs, a memória
azonnal felszabadul, amikor az utolsó hivatkozás megszűnik.

**Áthelyezés:** az `x = f(x)` és az `xs[i] = f(xs[i])` alakú értékadásnál (helyi változó, egyszerű
index) a fordító az értéket hivatkozásnövelés nélkül adja át, így a hívott függvény helyben
módosíthatja – másolás nélkül. Az értékszemantika ettől nem változik: ha az értéknek más példánya
is van (pl. egy másik változóban vagy egy closure-ben), az módosítás előtt ugyanúgy lemásolódik.

**Tárolás (3.6, a programból nem látszik, csak a sebességen):**
- a `[bool]` lista elemenként egy bájt;
- a *lapos* rekordok (minden mező szám vagy `bool`: `int`, `float`, `f32`, fix szélességű egész,
  `bool`) listája a rekordokat érték szerint, egymás után tárolja – mint a C++ `std::vector<struct>`.
  `ps[i].x` közvetlenül a listából olvas; aki az elemet értékként veszi ki (`q := ps[i]`,
  `for p in ps`, `pop`, egy függvény argumentuma), önálló másolatot kap. Az `xs[i] = f(xs[i])`
  áthelyezésnél az elem helyben módosul, ha `f` a paraméterét csak olvassa / írja és minden ága
  `return p` (a fordító ellenőrzi); különben másolat megy be, és az eredmény visszamásolódik;
- a csak belülről írt, értékként tovább nem adott lista / rekord írás előtti másolásvizsgálata
  egyszer fut (a ciklus előtt, ill. a függvény elején), nem minden írásnál.

## Függvények
```
fn nev(a: int, b: float) -> bool
    return float(a) < b
```
- a paraméter a hívó értékének független másolata: módosítható, a hívónál nem látszik

### Pont-szintaxis
`x.f(a, b)` ugyanaz, mint `f(x, a, b)` – nincsenek metódusok, a függvények a modulban élnek:
```
pub fn hossz(p: Pont) -> float
    return gyok(p.x * p.x + p.y * p.y)

p.hossz()          # = hossz(p)
v.plusz(w).plusz(u)
```
A fordító a függvényt itt keresi, ebben a sorrendben:
0. ha a fogadó rekordnak van ilyen nevű, függvény típusú mezője, azt hívja (`gomb.kattintas(x)`)
1. a látható függvények (saját modul, előtag nélkül importált nevek)
2. a fogadó rekordtípusát definiáló modul `pub` függvényei – így `p.hossz()` akkor is működik,
   ha a `geo` modulból csak a `Pont` típust használod
- paraméterek típusa kötelező; `-> típus` nélkül a függvény nem ad vissza értéket
- értéket visszaadó függvénynek minden ágon `return`-nel kell végződnie
  (vagy `while true` ciklusban, amiből csak `return`-nel lehet kilépni)
- a függvények sorrendje tetszőleges (előre is hívhatók), rekurzió megengedett
- típusnév (`int`, `float`, ...) nem lehet függvénynév

## Függvények értékként
A függvény érték: változóban, paraméterben, rekordmezőben, listában tárolható és visszaadható.
```
fn alkalmaz(f: fn(int) -> int, x: int) -> int
    return f(x)

alkalmaz(duplaz, 21)          # nevesített függvény
alkalmaz(x => x + 1, 41)      # lambda
```

### Lambda
```
x => x * 2                    # egy paraméter
(a, b) => a + b               # több paraméter
(x: int) => x * 2             # kiírt típussal
() => "kész"                  # paraméter nélkül
```
- a paraméterek típusa a környezetből kikövetkeztethető (várt függvénytípus, pl. paraméter
  vagy `map`); ha nincs ilyen, ki kell írni: `f := (x: int) => x * 2`
- kifejezéstörzsnél a kifejezés értéke a visszatérési érték

### Többsoros lambda (blokktörzs)
Ha a `=>` után sorvége jön, a következő behúzott blokk a törzs; értéket `return` ad vissza
(a visszatérési típust az első `return` dönti el, ha a környezet nem adja meg).
```
besorol := (x: int) =>
    if x < 0
        return "negatív"
    return "nemnegatív"
```

### Záró lambda
Hívás után, a sor végén álló lambda a hívás **utolsó argumentuma** – callbackekhez:
```
xs.each() x =>
    print(x)

idozito.utana(100) =>          # paraméter nélküli: csak `=>`
    print("lejárt")

osszeg := xs.reduce(0) (acc, x) =>
    return acc + x
```

### Elkapás (closure)
A lambda a használt külső változókat **létrehozáskor, érték szerint** másolja; a lambdán belül
ezek nem írhatók. Közös, változó állapotra a modulváltozó való.
```
szorzo := 3
f := (x: int) => x * szorzo
szorzo = 10
f(2)                          # 6
```

### Listafüggvények
| hívás | eredmény |
|---|---|
| `xs.each(f)` | `f` minden elemre (a visszatérési érték eldobódik) |
| `xs.map(f)` | új lista `f(x)` értékekből |
| `xs.filter(f)` | az elemek, amelyekre `f(x)` igaz (`f: fn(T) -> bool`) |
| `xs.reduce(kezdo, f)` | összesítés: `f(acc, x)` |
| `xs.par_map(f)`, `xs.par_filter(f)` | mint a `map` / `filter`, több szálon (3.6; lásd: Párhuzamos listaműveletek) |
| `xs.par_reduce(kezdo, f)` | összesítés több szálon; `f: fn(T, T) -> T` asszociatív legyen |

A függvényértékekre az `==` nem alkalmazható.

## Generikus függvények és rekordok
```
record Par[A, B]
    elso: A
    masodik: B

fn elso_vagy[T](xs: [T], alap: T) -> T
    if len(xs) == 0
        return alap
    return xs[0]

fn lekepez[T, U](xs: [T], f: fn(T) -> U) -> [U]
    ki: [U] = []
    for x in xs
        ki.push(f(x))
    return ki

n := elso_vagy([3, 4], 0)              # T = int
p := Par(elso: 1, masodik: "egy")      # Par[int, string]
q: Par[float, bool] = Par(elso: 2.5, masodik: true)
hosszak := lekepez(["a", "bb"], s => len(s))    # [int]
x := elso_vagy[float]([], 1.5)         # kiírt típusargumentum (egy típusparaméternél)
```
- a típusparaméterek a név után, szögletes zárójelben; a hívásnál az argumentumokból (a rekordnál
  a mezőkből vagy a várt típusból) adódnak, ellentmondásnál fordítási hiba
- megvalósítás: **típusonkénti példányosítás** – minden típuskombinációhoz külön függvény, illetve
  rekordtípus készül (`Par[int, string]`), így futásidőben nincs többletköltség
- a törzs a példányosításkor ellenőrződik: ha egy művelet egy adott típusra nem értelmezett
  (pl. `x * 2` szövegre), a hiba a sablon sorát és a példányt (`dupla[string]`) nevezi meg
- generikus függvény is lehet `async` és rekurzív; pont-szintaxissal is hívható (`xs.elso_vagy(0)`)
- **megkötés**: `fn legnagyobb[T: Rendezheto](xs: [T]) -> T`, `record Doboz[T: Szam]`. Beépített
  megkötések:

  | megkötés | típusok |
  |---|---|
  | `Szam` | `int`, `float`, `f32`, fix szélességű egészek (aritmetika, összehasonlítás) |
  | `Rendezheto` | számok és `string` (`<`, `>`, `rendez`) |
  | `Kulcs` | egész számok, `string`, `bool` (szótárkulcs) |

  A megkötést a hívás (rekordnál a típus) helyén ellenőrzi a fordító, a megkötést megnevező
  hibaüzenettel; a megkötés nélküli paraméter továbbra is bármi lehet, ha a törzs rá értelmes.
  Saját megkötés (interfész) nincs; egyedi művelet függvényértékként adható át

## Aszinkron végrehajtás
```
async fn letolt(nev: string, ms: int) -> string
    await ido.var(ms)
    return nev + " kész"

fn main()
    a := letolt("a", 100)      # a hívás azonnal visszatér: Task[string]
    b := letolt("b", 100)      # a két feladat egyszerre fut
    io.print(await a)          # await: megvárja az eredményt
    io.print(await b)
```
- az `async fn` hívása **feladatot indít**, és azonnal `Task[T]`-t ad vissza (T a deklarált
  visszatérési típus); a feladat a háttérben fut
- `await t` megvárja a feladatot, és az eredményét adja; a várakozás nem foglal szálat
- `await` csak `async fn` függvényben, async lambdában és a `main`-ben állhat (sima lambdában nem);
  sima függvényben a `t.get()` vár (lásd: Hagyományos aszinkron végrehajtás)
- a `main` nem lehet `async`, de használhat `await`-et
- a program akkor ér véget, ha a `main` és minden elindított feladat / időzítő befejeződött
- az async függvény értékként is átadható (`f := letolt`): a hívása ugyanúgy feladatot indít,
  a típusa `fn(string, int) -> Task[string]`

### Async lambda
```
szorzo := 3
f := async (x: int) =>
    await ido.var(10)
    return x * szorzo
t := f(7)                  # Task[int]
eredmenyek := await ido.mind([f(1), f(2)])
```
- az `async` lambda törzsében állhat `await`; a hívása feladatot indít, és `Task[T]`-t ad
- a külső változókat érték szerint kapja el, mint a sima lambda

### Csatornák
```
async fn termelo(cs: Csatorna[int])
    for i in 0..10
        await cs.kuld(i)        # vár, ha a csatorna tele van
    cs.lezar()

fn main()
    cs := csatorna[int](16)     # vagy: cs: Csatorna[int] = csatorna(16)
    termelo(cs)
    for x in cs                 # amíg le nem zárják és ki nem ürül
        io.print(x)
```
- `csatorna[T](n)`: legfeljebb `n` elemű sor a feladatok között; típusa `Csatorna[T]`
- `cs.kuld(x)` → `Task`: teljesül, ha az érték bekerült (tele csatornánál a küldő vár)
- `cs.fogad()` → `Task[T!]`: a következő érték; lezárt és kiürült csatornán hiba
  („a csatorna lezárult”)
- `cs.lezar()`: több küldés nem lehet (a lezárt csatornába küldés futásidejű hiba); a várakozó
  fogadók hibaértéket kapnak. `cs.hossz()`: a várakozó értékek száma
- `for x in cs` a csatorna lezárásáig olvas; `await`-et használ, ezért async függvényben és a
  `main`-ben állhat

### Párhuzamosság
A feladatok **több szálon, párhuzamosan** futnak (legfeljebb annyi szálon, ahány processzormag van;
`AURELA_SZALAK=N` környezeti változóval állítható). A szálak igény szerint indulnak: a program egy
szálon kezd, újabb csak akkor jön létre, amikor egy feladatnak nem jut szabad szál – így a rövid,
egyszálú programok azonnal indulnak. A blokkoló rendszerhívásban (programra várás, billentyű- vagy
sorolvasás) álló szál nem számít bele a korlátba, így egymagos gépen sem akad el a többi feladat.
A feladat `await` után bármelyik szálon folytatódhat.

Biztonság:
- az értékek (string, lista, rekord, closure) a szálak között is értékként viselkednek –
  a referenciaszámlálás atomi, a copy-on-write miatt egy módosítás sosem látszik máshol
- a **modulváltozókat** közvetlenül használó függvények kölcsönös kizárással futnak: minden
  modulnak saját zárja van, így egy modul függvénye – pl. `szamlalo.novel()` – atomi, a független
  modulok pedig nem várnak egymásra. A zárat `await`-nél a függvény elengedi, utána visszaveszi
  (az `await` két oldala között más feladat is módosíthatja az állapotot)
- a zárak a modulok függőségi sorrendjében (az importált modul előbb) csökkenő sorrendben
  vehetők fel; ha egy hívás ezzel ellentétes irányú (pl. egy visszahívás a hívó modulba), a
  feladat a nála lévő zárakat elengedi és sorrendben visszaveszi – holtpont nem lehet, de a
  külső függvény ilyenkor nem atomi a visszahívás idejére
- ha minden feladat egy soha be nem fejeződő feladatra vár, a program holtpont-hibával leáll

### Párhuzamos listaműveletek (3.6)
Adatpárhuzamos feldolgozás a CPU minden magján, egyetlen szóval – szálkezelés, zár és `join`
nélkül:
```
lepesek := pontok.par_map(mandelbrot)              # [int], a sorrend a bemenetéé
primek := szamok.par_filter(prim)                  # a megtartott elemek sorrendben
osszeg := lepesek.par_reduce(0, (a, b) => a + b)   # asszociatív f: a részeredmények f-fel fűződnek
```
- a lista szeletekre bomlik, minden szelet egy feladat az ütemezőben (`AURELA_SZALAK` szerinti
  szálon); 4096 elem alatt minden sorosan, a hívó szálán fut (ott a szálindítás többe kerülne)
- az eredmény **azonos a soros változatéval** (`map`, `filter`; a `par_reduce` asszociatív
  függvénnyel); a `par_reduce` kezdőértéke és eredménye az elem típusa: a szeletek az első
  elemüktől összesítenek, utána `f(…f(f(kezdo, r0), r1)…, rk)`
- a függvény **lambda vagy nevesített függvény** legyen (nem változóban tárolt érték): a
  képesség-ellenőrző a törzsét és mindent, amit hív, a párhuzamos célra vizsgálja. Szabad:
  foglalás (string, lista, rekord), lebegőpontos szám, rekurzió, beágyazott `par_*`, a tiszta
  beépítettek (szöveg-, lista-, szótár-, `math` – a `math.veletlen*` kivételével). Tilos:
  modulváltozó, kiírás, I/O (fájl, rendszer, hálózat, terminál), async / await, C-hívás,
  ismeretlen függvényérték hívása – fordítási hiba a hellyel, az okkal és a hívásláncon:
  ```
  x.aur:7:26: hiba: ez a függvény nem futtatható párhuzamosan: kiírás (print) (4. sor) (hívásláncon át: lambda0 → kiir)
  ```
- miért biztonságos: a lambda az elkapott változókat érték szerint, csak olvashatóan kapja, a
  hivatkozásszámlálás atomikus, a copy-on-write miatt egy módosítás sosem látszik a másik szálon,
  és minden szelet a saját kimeneti tartományába ír – adatverseny nem lehet. A tiltólista a
  determinizmust (azonos eredmény, kiírási sorrend) és a holtpontmentességet védi (a modulzárat
  a hívó tarthatja)
- a hívó a szeletek megvárásakor – mint az `await` – elengedi a modulzárait
- a szeletben fellépő futásidejű hiba (pl. túlcsordulás) a programot leállítja, a sorszámmal;
  `rendszer.vedett(…)` alatt is (a hiba nem alakul `T!` értékké)
- sebesség (16 szálas gép, `meres/par_*`): az idiomatikus egyszálú C++-nál ~5×, a kézzel
  `std::thread`-ekre bontott C++-szal egyenlő; a lebegőpontos számításhoz `--profil fast` (FMA,
  mint a C++ `-ffast-math`)

### Hagyományos (C++-szerű) aszinkron végrehajtás (3.5)
Az `async fn` / `await` mellett – ha kell – a C++ `std::async` / `std::future` mintája is
használható: **bármely** függvény (sima, async, lambda, függvényérték) feladatként indítható, és
az eredményére **bármely** függvényben (sima függvényben, sima lambdában is) blokkolva lehet várni.
```
fn fib(n: int) -> int
    …

fn parhuzamos(ns: [int]) -> [int]               # sima függvény
    feladatok: [Task[int]] = []
    for n in ns
        feladatok.push(async(fib, n))           # std::async(std::launch::async, fib, n)
    return feladatok.map(t => t.get())          # future.get()

fn main()
    h := async(:halasztott, fib, 30)            # std::launch::deferred: még nem fut
    t := async(osszead, 2, 3)                   # több argumentum
    if not t.wait_for(100)                      # future.wait_for: legfeljebb 100 ms
        print("még dolgozik")
    t.wait()                                    # future.wait
    print(h.get() + t.get())
    k := async(x => x * x, 12)                  # lambdával
    print(await k)                              # az await ugyanúgy működik rá
```
| forma | jelentés (C++ megfelelő) |
|---|---|
| `async(f, a, b)` / `async(:azonnal, f, a, b)` | `f(a, b)` feladatként indul → `Task[T]` (`std::async(std::launch::async, …)`); async függvénynél is `Task[T]` (nem `Task[Task[T]]`) |
| `async(:halasztott, f, a)` | a feladat csak az első várakozáskor (`get`, `wait`, `await`, `ido.mind`) indul el (`std::launch::deferred`); ha senki sem vár rá, nem fut le |
| `t.get()` → `T` | megvárja és visszaadja az eredményt (többször is hívható) |
| `t.wait()` | megvárja, az eredményt nem veszi át |
| `t.wait_for(ms)` → `bool` | legfeljebb `ms` ezredmásodpercig vár; `true`, ha elkészült. A még el nem indult halasztott feladatot nem indítja el (`false`), mint a C++ `future_status::deferred` |
| `t.kesz()` → `bool` | elkészült-e (nem vár) |

- a `get` / `wait` / `wait_for` minden `Task`-on működik (az `async fn` hívásának, az
  `ido.var`-nak, a `fajl.olvas`-nak a feladatán is); a hibás (`T!`) eredményt a szokásos
  `try` / `else` kezeli: `n := try async(beolvas, ut).get()`
- a várakozás nem foglal szálat (a feladat felfüggesztődik, a szál mást futtat), ezért
  egymagos gépen és sima függvényből hívva sem akad el a program
- a `get` / `wait` / `wait_for` – az `await`-hez hasonlóan – **felfüggesztési pont**: a modulzárat
  a várakozás idejére elengedi. Ha egy modulváltozót közvetlenül használó sima (nem async)
  függvényben áll, a fordító figyelmeztet: a függvény a várakozás alatt nem atomi
- `rendszer.vedett(async(f, x))` is használható (a feladat védetten indul)
- GPU-n és BPF-ben nem használható (mint minden async művelet)

### Beépített aszinkron modulok
| függvény | eredmény |
|---|---|
| `ido.var(ms)` | `Task` – `ms` ezredmásodperc múlva teljesül |
| `ido.utana(ms, cb)` | `cb: fn()` lefut `ms` múlva (új feladatban); záró lambdával: `ido.utana(100) =>` |
| `ido.most()` | `int` – a program indulása óta eltelt ezredmásodpercek |
| `ido.mind(ts)` | `Task[[T]]` – a `[Task[T]]` lista összes eredménye, sorrendben |
| `io.sor()` | `Task[string]` – egy sor a standard bemenetről (fájl végén `""`) |
| `fajl.olvas(ut)` | `Task[string!]` – a fájl teljes tartalma, vagy hiba |
| `fajl.ir(ut, szoveg)` | `Task[!]` – a fájl felülírása, vagy hiba |
| `fajl.letezik(ut)` | `bool` |
| `fajl.olvas_bajtok(ut)` | `Task[[int]!]` – bináris fájl bájtjai (0..255) |
| `fajl.olvas_nyers(ut)` | `Task[bajtok!]` – a fájl tartalma bájtsorként |
| `fajl.ir_nyers(ut, b)` | `Task[!]` – a fájl felülírása a bájtsorral |
| `fajl.ir_bajtok(ut, bajtok)` | `Task[!]` – bináris fájl írása (0..255-ön kívüli érték: hiba) |
| `fajl.meret(ut)` | `int!` – a fájl (vagy blokkeszköz) mérete bájtban |
| `fajl.olvas_helyrol(ut, hely, n)` | `bajtok!` – n bájt a megadott helytől (lemezképekhez, eszközökhöz) |
| `fajl.ir_helyre(ut, hely, b)` | `!` – a bájtsor beírása a megadott helyre (a fájl többi része marad) |
| `fajl.letrehoz_meret(ut, n)` | `!` – n bájtos (ritka) fájl létrehozása, pl. lemezképnek |
| `fajl.lista(ut)` | `[string]!` – a könyvtár bejegyzései ábécérendben, `.` és `..` nélkül |
| `fajl.konyvtar_e(ut)` | `bool` – létező könyvtár-e |
| `fajl.uj_konyvtar(ut)` | `!` – könyvtár létrehozása a hiányzó szülőkkel együtt (ha már van, nem hiba) |
| `fajl.torol(ut)` | `!` – fájl, hivatkozás vagy üres könyvtár törlése |
| `fajl.atnevez(regi, uj)` | `!` – átnevezés / áthelyezés ugyanazon a fájlrendszeren |
| `fajl.jogok(ut, mod)` | `!` – jogosultságok beállítása, pl. `fajl.jogok("x", 0o755)` |
| `fajl.hivatkozas(cel, ut)` | `!` – szimbolikus hivatkozás az `ut` helyen, amely a `cel`-ra mutat |

A `fajl.lista` és a további könyvtárműveletek nem feladatot adnak, hanem azonnal visszatérnek.

### A rendszer modul
`use rendszer` – külső programok indítása. A program nevét a `PATH`-ban is keresi; az argumentumok
listaként adhatók át (nincs shell, így nincs idézőjelezési gond).

| függvény | eredmény |
|---|---|
| `rendszer.indit(prog, args)` | `int!` – háttérfolyamat indítása (be- és kimenete `/dev/null`), az eredmény a folyamat azonosítója |
| `rendszer.fut(pid)` | `bool` – fut-e még a folyamat (a befejeződöttet begyűjti) |
| `rendszer.leallit(pid)` | `bool` – SIGTERM, 2 mp múlva SIGKILL; `true`, ha a folyamat futott |
| `rendszer.futtat(prog, args)` | `Task[int!]` – lefuttatja a terminálon és megvárja; a kilépési kód (jelzésnél 128 + jelzés) |
| `rendszer.kimenet(prog, args)` | `Task[string!]` – a program szabványos kimenete; nem 0 kilépési kódnál hiba |
| `rendszer.indit_kimenettel(prog, args, kimenet)` | `int!` – háttérfolyamat, kimenete és hibakimenete a `kimenet` fájlba (hozzáfűzve; pl. `/dev/console`) |
| `rendszer.var_ra(pid)` | `int` – megvárja az `indit`-tal indított folyamatot; a kilépési kód (jelzésnél 128 + jelzés) |
| `rendszer.modul_betolt(ut, parameterek)` | `!` – kernelmodul betöltése (a tömörítettet a kernel bontja ki) |
| `rendszer.veletlen_bajtok(n)` | `bajtok` – kriptográfiai minőségű véletlen (getrandom) |

```
p := try rendszer.indit("mpv", ["--no-video", url])
verzio := try await rendszer.kimenet("uname", ["-r"])
rendszer.leallit(p)
```
Rendszerfüggvények (azonnal visszatérnek; a `!` eredményűek hibaszövege a műveletet, az útvonalat és
a rendszer hibaüzenetét tartalmazza):

| függvény | eredmény |
|---|---|
| `rendszer.csatol(forras, cel, tipus, opciok)` | `!` – fájlrendszer csatolása (`mount`); az `opciok` a fájlrendszernek szól (pl. `"mode=755"`), a `ro` előtag csak olvasható csatolást kér |
| `rendszer.lecsatol(cel)` | `!` – lecsatolás |
| `rendszer.kikapcsol()`, `rendszer.ujraindit()` | `!` – a gép leállítása (előtte `sync`); csak a rendszer első folyamata (vagy `CAP_SYS_BOOT` joggal) teheti |
| `rendszer.begyujt()` | `[int]` – a befejeződött árva gyermekfolyamatok begyűjtése, várakozás nélkül; az `indit` / `futtat` / `kimenet` folyamatait nem veszi el |
| `rendszer.pid()`, `rendszer.felhasznalo()` | `int` – a saját folyamatazonosító, a felhasználó azonosítója |
| `rendszer.kornyezet(nev)` | `string` – környezeti változó értéke, hiányzónál `""` |
| `rendszer.kornyezet_beallit(nev, ertek)` | `!` – környezeti változó beállítása (a később indított programok is öröklik) |
| `rendszer.gepnev()`, `rendszer.gepnev_beallit(nev)` | `string`, `!` |
| `rendszer.munkakonyvtar()`, `rendszer.konyvtarba(ut)` | `string`, `!` |
| `rendszer.szulo()` | `int` – a szülőfolyamat azonosítója |
| `rendszer.vedett(munka(x))` | `Task[T!]` – védett feladat (lásd: Futásidejű hibák) |
| `rendszer.kornyezet_nevek()`, `rendszer.kornyezet_torol(nev)` | `[string]` (ábécérendben), `!` |
| `fajl.futtathato(ut)` | `bool` – futtatható közönséges fájl-e |
| `fajl.info(ut)` | `[int]!` – (lstat) típus (0 fájl, 1 könyvtár, 2 hivatkozás, 3 egyéb), jogok, méret, módosítás ideje (unix), uid, gid, linkszám, inode, 512 bájtos blokkok |
| `fajl.hivatkozas_celja(ut)` | `string!` – a szimbolikus hivatkozás célja |
| `fajl.idobelyeg(ut, mp)`, `fajl.tulajdonos(ut, uid, gid)` | `!` – időbélyeg (mp < 0: most); tulajdonos (-1: változatlan) |
| `rendszer.fajlrendszer(ut)` | `[int]!` – (statvfs) blokkméret, összes, szabad, elérhető blokk |
| `ido.unix()`, `io.program_neve()` | `int` – az idő unix-másodpercben; `string` – a program hívott neve (többhívású binárishoz) |
| `ido.mikro()` | `int` – monoton óra mikroszekundumban (időméréshez; a kezdőpontja tetszőleges) |
| `rendszer.gyerek_cpu()` | `[int]` – a befejezett és begyűjtött gyerekfolyamatok CPU-ideje: `[felhasználói, rendszer]` µs |

### Csővezetékek és munkák
Parancsértelmezőhöz: a parancsok csővel összekötve, közös folyamatcsoportban futnak; az előtérben
futó munka megkapja a terminált (Ctrl+C, Ctrl+Z neki szól).

| függvény | eredmény |
|---|---|
| `rendszer.csovezetek(parancsok, atiranyitasok, eloter)` | `[int]!` – `parancsok: [[string]]` (egy-egy program és argumentumai), `atiranyitasok: [[string]]` parancsonként hármasokban: fd, mód, cél; a mód `"r"` (olvasás), `"w"` (felülírás), `"a"` (hozzáfűzés) vagy `"d"` (a cél fd másolata, pl. `["2", "d", "1"]` a `2>&1`) |
| `rendszer.munka_folytat(csoport, eloter)` | `[int]!` – megállított vagy háttérben futó munka folytatása |
| `rendszer.munka_allapot(csoport)` | `[int]` – várakozás nélkül |

Az eredmény `[állapot, kód, csoport]`: az állapot 0 (fut a háttérben), 1 (befejeződött – a kód a
csővezeték utolsó tagjáé, jelzésnél 128 + a jelzés), 2 (megállt, pl. Ctrl+Z), ismeretlen
csoportnál -1. Indítás előtt a program saját kimenete kiürül, így a sorrend megmarad.

### A terminal modul
`use terminal` – sorszerkesztőhöz és munkakezeléshez.

| függvény | eredmény |
|---|---|
| `terminal.e()` | `bool` – a be- és a kimenet terminál-e |
| `terminal.atvesz()` | `!` – a program folyamatcsoportja kerül előtérbe, a munkakezelés jelzéseit (Ctrl+C, Ctrl+Z) figyelmen kívül hagyja; vezérlő terminál nélkül (az init konzolján) új munkamenetet nyit a konzol valódi eszközén |
| `terminal.visszaad()` | a terminál eredeti módja és előtere (kilépés előtt) |
| `terminal.nyers(be)` | `!` – nyers mód: minden billentyű azonnal, visszhang és jelzések nélkül; `false`: vissza |
| `terminal.billentyu()` | `Task[string]` – egy billentyű: karakter, vezérlőkarakter (`"\x03"` a Ctrl+C) vagy teljes escape-szekvencia (`"\e[A"` a felfelé nyíl); a bemenet végén `""` |
| `terminal.oszlopok()`, `terminal.sorok()` | `int` – a terminál szélessége és magassága (alapból 80 × 24) |
| `terminal.pty_indit(prog, args)`, `pty_pid(m)` | `int!` – a program egy új pszeudoterminálon (vezérlő terminálként, a mostani mérettel); a mester oldal leírója; a program azonosítója (a `rendszer.var_ra`-hoz) |
| `terminal.pty_olvas(m, max)`, `pty_ir(m, b)`, `pty_meret(m, sorok, oszlopok)` | `bajtok!` (üres: a program lezárta) / `!` / – a pszeudoterminál olvasása, írása, mérete |
| `terminal.tty_bemenet()` | `!` – a szabványos bemenet a vezérlő terminál lesz (a csőből olvasó lapozó a billentyűket onnan kapja) |

### Jelzések
```
async fn leallitasra_var()
    jel := await rendszer.jelzes([rendszer.SIGTERM, rendszer.SIGINT])
    print("leállok: " + rendszer.jelzes_neve(jel))
    mentes()
    io.kilep(0)

fn main()
    leallitasra_var()                    # a háttérben vár, a program közben dolgozik
    ...
```
| függvény | eredmény |
|---|---|
| `rendszer.jelzes(jelek)` | `Task[int]` – a felsorolt jelzések közül az elsőként érkező száma; ha a jelzés akkor jön, amikor senki nem vár rá, a következő hívás azonnal megkapja |
| `rendszer.jelzes_kuld(pid, jel)`, `rendszer.jelzes_csoportnak(csoport, jel)` | `!` – jelzés egy folyamatnak / folyamatcsoportnak |
| `rendszer.jelzes_mindenkinek(jel)` | `!` – minden folyamatnak, amelynek a program küldhet (az init leállításához) |
| `rendszer.jelzes_figyelmen_kivul(jel)`, `rendszer.jelzes_alap(jel)` | `!` – a jelzés figyelmen kívül hagyása / az alapértelmezett kezelés |
| `rendszer.jelzes_neve(jel)` | `string` – pl. `"SIGTERM"` |
| `rendszer.ctrl_alt_del_jelzes()` | `!` – a Ctrl+Alt+Del ne indítsa újra azonnal a gépet, hanem SIGINT-et küldjön az initnek |

Konstansok: `rendszer.SIGHUP`, `SIGINT`, `SIGQUIT`, `SIGKILL`, `SIGUSR1`, `SIGUSR2`, `SIGPIPE`, `SIGALRM`,
`SIGTERM`, `SIGCHLD`, `SIGCONT`, `SIGSTOP`, `SIGTSTP`, `SIGWINCH`, `SIGPWR`.
- a figyelt jelzés kezelője a programé marad (a `SIGKILL` és a `SIGSTOP` nem figyelhető); az
  indított programok az alapértelmezett kezelést kapják
- a jelzésre váró feladat külső eseménynek számít, mint az időzítő: a program addig fut

A háttérfolyamat a programmal egy folyamatcsoportban fut, így a Ctrl+C azt is leállítja; rendes
kilépés előtt a `rendszer.leallit` hívása a program dolga.

## Külső (C) függvények
C-könyvtár függvénye csak **unsafe module**-ban hívható. A modul kifelé biztonságos felületet
ad: a `pub` függvényei és rekordjai nem tartalmazhatnak nyers mutatót, így a hétköznapi kódba
nem kerülhet memóriahiba.
```
unsafe module zlib                  # a fájl első sora
use memoria

extern "z" fn compressBound(hossz: u64) -> u64        # "z": szerkesztés a libz-vel (-lz)
extern "z" fn compress2(cel: mutato, cel_hossz: mutato, forras: bajtok, hossz: u64, szint: i32) -> i32
extern "C" fn strlen(s: string) -> u64                 # "C": a libc függvénye

pub fn tomorit(adat: bajtok, szint: int) -> bajtok!   # kifelé: bajtok és hibaérték
    hatar := compressBound(u64(len(adat)))
    cel := memoria.foglal(int(hatar))
    hossz := memoria.foglal(8)
    memoria.ir_u64(hossz, hatar)
    kod := compress2(cel, hossz, adat, u64(len(adat)), i32(szint))
    ki := memoria.olvas_bajtok(cel, int(memoria.olvas_u64(hossz)))
    memoria.felszabadit(cel)
    memoria.felszabadit(hossz)
    if kod != 0
        return hiba("zlib-hiba: " + string(kod))
    return ki
```
A teljes példa: `examples/zlib/`.

- `extern "könyvtár" fn név(paraméterek) [-> típus]`, törzs nélkül; a név a C-függvény neve.
  A `"C"` a libc (és a libm); más név esetén a program a `lib<név>`-vel szerkesztődik
  (`--statikus` fordításnál ennek musl-lal fordított statikus változata kell)
- az extern függvény nem lehet `pub`, és nem adható át értékként
- paraméter: szám (`int` = C `int64_t`, `i32` = `int`, `u8` = `unsigned char` …, `f32` = `float`,
  `float` = `double`), `bool`, `mutato`, `string` (NUL-lal zárt `const char*`, a hívás idejére),
  `bajtok` (az adatára mutató `const` pointer – a C nem írhat bele); eredmény: szám, `bool`, `mutato`
- változó argumentumszámú függvény (pl. `printf`) és C-ből visszahívott Aurela-függvény még nem lehet
- a `mutato` típus és a `use memoria` csak unsafe module-ban áll; a `mutato` értékek `==`-vel
  összehasonlíthatók (`p == memoria.null()`), kiírva `mutato(0x…)`
- a `unsafe` és az `extern` nem foglalt szó (csak a fájl elején, illetve modulszinten szöveg előtt
  van ilyen jelentésük)

### A memoria modul
| függvény | eredmény |
|---|---|
| `memoria.foglal(n)`, `memoria.felszabadit(p)` | `mutato` – n nullázott bájt; felszabadítás |
| `memoria.null()`, `memoria.eltol(p, n)` | `mutato` |
| `memoria.olvas_bajtok(p, n)`, `memoria.ir_bajtok(p, b)` | n bájt másolata bájtsorként; bájtsor bemásolása |
| `memoria.szoveg(p)`, `memoria.szovegbol(s)` | NUL-lal zárt C-szöveg másolata; a szöveg C-másolata (felszabadítandó) |
| `memoria.olvas_u8 / i32 / u32 / u64 / int / mutato(p)` | a megadott típusú érték a gép bájtsorrendjében |
| `memoria.ir_u8 / i32 / u32 / u64 / int / mutato(p, x)` | írás |

A `memoria` függvényei a mutatót nem ellenőrzik: hibás címnél a program összeomlik, mint C-ben.
Ezért él csak unsafe module-ban, és ezért adja kifelé a modul másolatban (bajtok, string) az adatot.

## GPU
```
use gpu

ys := await gpu.map(xs, x => x * x + 1)              # Task[[U]]
s := await gpu.reduce(ys, 0, (a, b) => a + b)        # Task[T]
t := gpu.map(xs, collatz)                            # nevesített függvény is lehet
# ... közben a CPU más munkát végezhet ...
eredmeny := await t
```
- `gpu.map(xs, f)`: `xs` szám (`int`, `float`, `f32`, fix szélességű egész) vagy `bool` elemű
  lista, vagy olyan rekordok listája, amelyeknek minden mezője ilyen; `f: fn(T) -> U`, ahol U
  szám vagy bool
- `gpu.zip(xs, ys, f)`: `f: fn(T, V) -> U`, elemenként `f(xs[i], ys[i])` (a két lista hossza
  egyezzen, különben futásidejű hiba)
- az elemek és a függvény értékei `int`, `float`, `f32` vagy `bool` típusúak lehetnek. Az **f32**
  32 bites float-ként kerül a GPU-ra: a 64 bites float nélküli GPU-kon (pl. sok integrált
  kártyán) csak az f32-es kernel futhat a GPU-n, a `float`-os a CPU-ra kerül
- `gpu.reduce(xs, kezdo, f)`: `f: fn(T, T) -> T` (T szám vagy bool, rekord nem); az eredmény `f(kezdo, ...)` alakban, tetszőleges
  csoportosításban áll össze, ezért `f` legyen **asszociatív** (pl. `+`, `*`, `min`, `max`)
- a fordító a függvényből OpenCL-kernelt készít (LLVM → SPIR-V), amely a programba ágyazódik;
  futáskor az OpenCL-t a futtatókörnyezet tölti be, fordítási függőség nincs
- **GPU-n futtatható függvény**: számokkal (`int`, `float`, `f32`, fix szélességű egészek) és
  `bool` értékekkel dolgozik; használhat helyi változókat, `if` / `while` / `for i in a..b`
  utasítást, `math` és `bit` függvényeket (a véletlenszám kivételével) és más ilyen függvényeket
  (rekurzió nélkül); nem érhet el modulváltozót, stringet, listát, nem írhat ki. A külső
  változókat (szám típusúakat) elkaphatja. A szabály megsértését a képesség-ellenőrző jelzi,
  megnevezve az okot
- **rekordok a GPU-n**: a lista eleme lehet (packed vagy közönséges) rekord, ha minden mezője szám
  vagy bool. A GPU-n futó függvény a rekordot olvashatja (`e.forras`), továbbadhatja és
  visszaadhatja, de nem hozhat létre újat, nem írhatja a mezőit, és lambdában nem kaphatja el.
  Így ugyanaz a rekordtípus szolgálhat a natív kódban, a GPU-n és a BPF-ben (példa: a tűzfal
  `szabaly.Esemeny` rekordja, lásd `aurela-linux/tuzfal`):
  ```
  packed record Esemeny
      forras: u32
      cel_port: u16
      proto: u8
      jelzok: u8

  fn pont(e: Esemeny) -> int
      if int(e.cel_port) < 1024
          return 2
      return 1

  pontok := await gpu.map(esemenyek, pont)       # [int]
  ```
- **futásidejű hiba a GPU-n**: a nullával osztás, a fix szélességű túlcsordulás és a tartományon
  kívüli átváltás a GPU-n is ugyanazzal az üzenettel és sorszámmal állítja le a programot, mint
  a CPU-n (a kernel munkaelemenként jelzi a hibát, a futtatókörnyezet a kernel után áll le)
- **visszaesés**: ha nincs GPU, ha a lista rövid (`AURELA_GPU_MIN`, alapból 1024 elem), vagy ha a
  kernel 64 bites float-ot használ, de az eszköz nem támogatja, ugyanaz a függvény a CPU-szálakon
  párhuzamosan fut – az eredmény mindig ugyanaz
- `gpu.elerheto()` (`bool`), `gpu.eszkoz()` (az eszköz neve)
- környezeti változók: `AURELA_GPU=0` (GPU kikapcsolása), `AURELA_GPU_DEBUG=1` (melyik útvonal fut)

## A halo modul
`use halo` – hálózat (IPv4): TCP, UDP, felületek, névfeloldás. A socketek egész számú leírók; a
blokkoló hívások (kapcsolódás, fogadás, küldés) nem tartják fel a többi feladatot.

| függvény | eredmény |
|---|---|
| `halo.feloldas(nev)` | `string!` – IPv4-cím: pontozott alak, `localhost`, `/etc/hosts`, DNS (`/etc/resolv.conf`) |
| `halo.tcp_kapcsolodik(cim, port)` | `int!` – kapcsolat (a cím név is lehet) |
| `halo.tcp_figyel(cim, port)` / `halo.elfogad(s)` | `int!` – figyelő socket („” cím: minden felület) / a következő kapcsolat |
| `halo.kuld(s, b)` / `halo.fogad(s, max)` | `!` – az egész bájtsor elküldése / `bajtok!`: legfeljebb `max` bájt, üres: a másik fél lezárta |
| `halo.udp_nyit(cim, port)` | `int!` – UDP-socket a címen (0-s port: bármelyik) |
| `halo.udp_kuld(s, cim, port, b)` / `halo.udp_fogad(s, max)` | `!` / `bajtok!` – egy csomag |
| `halo.felado(s)` | `string` – az utolsó fogadott UDP-csomag vagy elfogadott kapcsolat feladója (`"cím:port"`) |
| `halo.icmp_nyit()` | `int!` – ICMP-socket: ping-socket, ha a `net.ipv4.ping_group_range` engedi, különben nyers socket (root) |
| `halo.icmp_kuld(s, cim, b)` / `halo.icmp_fogad(s, max)` | `!` / `bajtok!` – egy ICMP-üzenet (fejléccel, IP-fejléc nélkül; a feladó a `halo.felado(s)`-sel) |
| `halo.ttl(s)` | `int` – az utolsó fogadott ICMP-üzenet TTL-je (0: ismeretlen) |
| `halo.idokorlat(s, ms)`, `halo.szoras(s, igen)`, `halo.eszkozhoz_kot(s, felulet)` | `!` – socketbeállítások |
| `halo.bezar(s)` | a socket lezárása |
| `halo.feluletek()`, `halo.felulet_cime(f)`, `halo.mac(f)` | a felületek nevei, IPv4-címe, hardvercíme |
| `halo.felulet_fel(f)`, `halo.felulet_le(f)`, `halo.cim_beallit(f, cim, elotag)`, `halo.ut_beallit(atjaro)` | `!` – felület be / ki, cím, alapértelmezett útvonal (root) |

Az Aurela Linux erre épülő könyvtárai (`aurela-linux/konyvtar`): `http` (HTTP/1.1-kliens), `json`,
`kivonat` (SHA-256, SHA-512), `ed25519` (aláírás és ellenőrzés, X25519-kulcscsere), `titkos`
(ChaCha20-Poly1305, AES-128-GCM, HMAC, HKDF), `tls` (TLS 1.3-kliens tanúsítvány-ellenőrzéssel),
`x509` (tanúsítványlánc a gyökértárig), `alairas` (RSA, ECDSA, Ed25519), `nagyszam`.

## Képesség-ellenőrző
A fordító minden függvényhez feljegyzi, mit használ (heapfoglalás: string, lista, szótár, rekord,
closure, hibaérték; lebegőpontos szám; fix szélességű szám; modulváltozó; async; kiírás; beépített
I/O-függvény; C-hívás; függvényérték hívása; nem korlátos ciklus; rekordmező írása) és hol, meg
hogy kit hív. A GPU-ra és a kernelbe (BPF) szánt kód ellenőrzése erre épül: minden cél egy
tiltólista, az ellenőrzés a belépési pontból a hívási láncon halad, és a rekurziót is felismeri.
A hibaüzenet a sértés sorát, az okát és a hívásláncot nevezi meg:
```
szuro.aur:4:21: hiba: a(z) 'szur' BPF-programban nem használható: lebegőpontos szám (hívásláncon át: szur → arany)
```

| képesség | GPU | BPF | párhuzamos (`par_*`) |
|---|---|---|---|
| heapfoglalás, rekurzió | nem | nem | igen |
| async, kiírás, I/O, C-hívás, ismeretlen függvényérték hívása | nem | nem | nem |
| lebegőpontos szám | igen | nem | igen |
| fix szélességű szám, packed record | nem | igen | igen |
| modulváltozó | nem | csak BPF-mapként | nem |
| nem korlátos ciklus (`while`, `for i in a..n` nem állandó `n`-nel) | igen | nem | igen |

A lambda és a nevesített függvény létrehozása a hívási gráfban élként szerepel (3.6), így egy
lista-műveletnek közvetlenül átadott lambda törzsét is látja az ellenőrzés; csak a változóban
tárolt függvényérték hívása számít ismeretlennek.

## BPF
A `@bpf("…")` jelölésű függvény a kernelben fut: a fordító BPF-programot készít belőle (LLVM
BPF-háttér), amely a natív programba ágyazódik, és a `bpf.betolt` tölti be a kernelbe (közvetlen
`bpf()` rendszerhívással, libbpf nélkül). A kernel ellenőrzője ugyanazt a programot kapja, amelyet a
fordító a képesség-ellenőrzővel már átengedett.
```
module szuro
use bpf

tiltott: {u32: u64} = {}        # BPF-modul szótára: BPF-map (a kernel és a vezérlő közös adata)

@bpf("xdp")
pub fn szur(cs: bpf.Xdp) -> int
    ip := Ipv4Fej.olvas(cs, 14) else =>
        return bpf.ATENGED              # csonka csomag
    if tiltott.van(ip.forras)
        tiltott[ip.forras] = tiltott[ip.forras] + 1
        return bpf.ELDOB
    return bpf.ATENGED

pub fn tilt(c: u32)                     # natív kód: ugyanaz a map, rendszerhívással
    tiltott[c] = 0
```
A vezérlő (natív kód): `prog := try bpf.betolt(szuro.szur, "eth0")`, `szuro.tilt(...)`,
`bpf.levalaszt(prog)`. Teljes példa: `examples/szuro` (XDP), `examples/figyelo` (tracepoint).

- programtípusok: `@bpf("xdp")` – paramétere `bpf.Xdp`; `@bpf("tracepoint/<kategória>/<név>")` –
  paramétere `bpf.Tracepoint`; `@bpf("lsm/<horog>")` – paramétere `bpf.Lsm`. A visszatérési
  típus `int`; XDP-nél a döntés: `bpf.ATENGED`, `bpf.ELDOB`, `bpf.MEGSZAKIT`, `bpf.VISSZAKULD`,
  `bpf.ATIRANYIT`. Az LSM-program **megfigyelő módban** fut: a fordító a döntését mindig
  „engedélyezett”-re (0) állítja, így egy hibás program sem zárhat ki a gépből
- `bpf.Xdp`: `cs.hossz()`, `cs.felulet()` (ifindex), `Rekord.olvas(cs, eltolas)` packed recordot
  olvas a csomagból; a fordító a határellenőrzést a kernel ellenőrzője által elfogadott alakban
  generálja, ezért az `else`-ág kötelező
- `bpf.Tracepoint`: `tp.u8(e)`, `u16`, `u32`, `i32`, `u64`, `i64` – a rekord e eltolású mezője
  (az eltolás fordításkor ismert; a mezők helye a tracefs `format` fájljában)
- `bpf.Lsm`: `k.arg(i)` – a horog i. argumentuma (`u64`); `k.utvonal(i)` – az i. argumentum
  (`struct file *`) teljes útvonala (`bpf.Ut`), amelyen `ut.vegzodik("…")` / `ut.kezdodik("…")`
  szövegliterállal hasonlít a kernelben. A `struct file` mezőinek helyét és a horog azonosítóját a
  betöltő a futó kernel BTF-jéből veszi (`/sys/kernel/btf/vmlinux`), így a program más
  kernelverzión is jó
- **sched_ext-ütemező (kísérleti)**: `@bpf("sched_ext/<visszahívás>")` – paramétere
  `bpf.Utemezo`; a visszahívás a `struct sched_ext_ops` egy tagja (`enqueue`, `dispatch`,
  `select_cpu`, `running`, `stopping`, `tick`, `init`, `exit` …). A program összes ilyen függvénye
  **egy ütemezőt** alkot, amelyet bármelyikük `bpf.betolt(f)`-je kapcsol be (felület nélkül), és a
  `bpf.levalaszt` kapcsol ki – ekkor (és ha az ütemező hibázik vagy elakad) a kernel saját
  ütemezője veszi vissza a feladatokat. `k.arg(i)` a visszahívás i. argumentuma;
  `k.globalis_sorba()` / `k.helyi_sorba()` az `enqueue`-ban a feladatot a globális / a helyi CPU
  sorába teszi az alapértelmezett időszelettel. A betöltő a futó kernel BTF-jéből építi fel a
  struct_ops térképet (a tagok sorszáma és helye), és linkkel csatolja. Kísérleti: a felület
  változhat; példa: `aurela-linux/utemezo`
  ```
  @bpf("sched_ext/enqueue")
  fn sorba(k: bpf.Utemezo) -> int
      k.globalis_sorba()
      szamlalo[0] = szamlalo[0] +% 1
      return 0
  ```
- segédfüggvények a BPF-kódban: `bpf.ido()` (ns), `bpf.cpu()`, `bpf.veletlen()`, `bpf.pid()` és
  `bpf.uid()` (tracepointban és LSM-ben)
- **gyűrűpuffer**: `esemenyek: bpf.Gyuru[Riasztas] = bpf.gyuru(65536)` (T packed record, a méret
  kettőhatvány bájt); a kernelben `esemenyek.kuld(Riasztas(…))`, a vezérlőben
  `esemenyek.fogad(ms) -> Riasztas!` (ms < 0: vár, amíg jön; időtúllépéskor hiba)
- **BPF-map**: a `@bpf` függvényt tartalmazó modul szótár típusú modulváltozói (kulcs és érték
  egész szám vagy bool, legfeljebb 10240 elem). Elérésük: `m[k]` (hiányzó kulcsnál 0),
  `m[k] = v`, `m.van(k)`, `m.torol(k)`, natív kódban `m.kulcsok()` is. A BPF-kódban a kernel
  segédfüggvényei, a natív kódban `bpf()` rendszerhívások lesznek ugyanabból a kifejezésből
- futásidejű hiba (túlcsordulás, osztás nullával, tartományon kívüli átváltás) a BPF-ben
  megszakítja a programot: XDP-nél `XDP_ABORTED`, tracepointnál 0 az eredmény
- a `@bpf` függvény közvetlenül nem hívható; a BPF-környezetet használó függvények csak
  BPF-programból hívhatók (a natív kódból hívás fordítási hiba)
- betöltéshez root jog (CAP_BPF, XDP-hez CAP_NET_ADMIN) kell
- **hibakeresés**: a BPF-kód sorinformációt és BTF-et kap (a forrás szövegével); ha a kernel
  ellenőrzője elutasítja a programot, a `bpf.betolt` hibaértéke megnevezi az Aurela-sort és az
  okot, alatta a napló vége:
  ```
  a(z) 'main.rossz' BPF-programot a kernel ellenőrzője elutasította (Permission denied):
    rossz_bpf.aur:9: x := tp.u64(4093)
    ok: invalid bpf_context access off=4093 size=4
  ```
  `AURELA_BPF_NAPLO=1` mellett a teljes napló a szabványos hibakimenetre kerül
- `aurela build --cel bpf szuro.aur -o szuro.bpf.o`: csak a BPF-objektum (ELF, programonként egy
  `aurela/<n>` szekció; a mapek `aur.map.<n>` szimbólumok), vizsgálathoz (`llvm-objdump -d`);
  ilyenkor nem kell `main`. `AURELA_BPF_IR=<könyvtár>` megtartja a BPF-re szánt IR-t és objektumot

## A bit modul
`use bit` – bitműveletek 64 bites egészeken. Közvetlen gépi utasításokra fordulnak, és
GPU-kernelben (`gpu.map` / `gpu.reduce`) is használhatók (a `szoveg` és az `ertek` kivételével).

| függvény | eredmény |
|---|---|
| `bit.es(a, b)`, `bit.vagy(a, b)`, `bit.kizaro(a, b)` | bitenkénti ÉS, VAGY, kizáró VAGY |
| `bit.nem(a)` | minden bit megfordítva (64 biten) |
| `bit.balra(x, n)`, `bit.jobbra(x, n)` | eltolás; a `jobbra` előjel nélküli (balról 0 jön be); n ∉ 0..63 → 0 |
| `bit.jobbra_elojeles(x, n)` | előjeles eltolás; n ∉ 0..63 → 0 vagy -1 (az előjel szerint) |
| `bit.forgat_balra(x, n, w)`, `bit.forgat_jobbra(x, n, w)` | forgatás az alsó w biten (w: 1..64), az eredmény w bites; n negatív is lehet |
| `bit.szamol(x)` | az 1-es bitek száma |
| `bit.van(x, i)` | `bool`: az i-edik bit 1-e (i ∉ 0..63 → false) |
| `bit.beallit(x, i)`, `bit.torol(x, i)`, `bit.valt(x, i)` | az i-edik bit 1-re / 0-ra / ellenkezőjére (i ∉ 0..63 → x változatlan) |
| `bit.maszk(n)` | az alsó n bit egyes (n ≤ 0 → 0, n ≥ 64 → -1) |
| `bit.szoveg(x, w)` | az alsó w bit szövegként, pl. `bit.szoveg(5, 8)` → `"00000101"` |
| `bit.ertek(s)` | `int!`: kettes számrendszerű szöveg értéke (`"1010"`, `"0b1010"`, `"1111_0000"`) |

Szám-literálok más számrendszerben: `0xFF` (16-os), `0b1010` (2-es), `0o17` (8-as); az aláhúzás
tagolásra használható (`0b1010_0101`). A 64 bitet kitöltő minta negatív szám: `0xFFFFFFFFFFFFFFFF == -1`.

## A math modul
`use math` – `math.gyok`, `hatvany`, `sin`, `cos`, `tan`, `ln`, `exp`, `lefele`, `felfele`,
`kerekit` (float → float), `abs`, `min`, `max` (int-re és float-ra), `veletlen()` (float a [0, 1)
tartományban), `veletlen_egesz(a, b)` (int az [a, b) tartományban), konstansok: `math.PI`, `math.E`.

## Változók
```
x := 5              # deklaráció, a típus kikövetkeztetett (int)
y: float = 2.0      # deklaráció kiírt típussal
x = x + 1           # felülírás (a típus nem változhat)
```
- minden változó felülírható
- `=` csak már deklarált változóra; `:=` csak új névre
- láthatóság: blokkszintű; a blokkon belül deklarált név a blokk után nem látszik
- egy látható nevet nem lehet újra deklarálni (nincs árnyékolás), testvérblokkokban viszont ugyanaz a név újra használható
- a kezdőértékben a változó még nem látszik (`x := x + 1` hiba)

## Utasítások
- értékadás, kifejezés-utasítás (pl. függvényhívás)
- `if <kif>` / `elif <kif>` / `else`
- `while <kif>`
- `return [kif]`
- átirányított kifejezés-utasítás: `kif > "fájl"`, `>>`, `<`, `2>`, `2>>` (lásd alább)

## Átirányítás (3.1)
A bash átirányításai egy kifejezés-utasítás idejére: amíg az utasítás fut, a standard kimenet,
bemenet vagy hibakimenet a megadott fájl. Utána minden visszaáll.
```
fn jelentes()
    io.print("Résztvevők: 3")
    io.hibat_ir("figyelmeztetés: egy név hiányzik")

fn main()
    jelentes() > "jelentes.txt"                  # a kimenet a fájlba (felülírja)
    io.print("Összesen: 3 fő") >> "jelentes.txt" # a fájl végére (hozzáfűz)
    jelentes() 2> "hibak.txt"                    # a hibakimenet a fájlba
    jelentes() > "ki.txt" 2>> "hibak.txt"        # több átirányítás egymás után
    await feldolgoz() < "be.txt" > "ki.txt"      # az io.sor() a be.txt sorait olvassa
    try await rendszer.futtat("sort", ["-r"]) < "be.txt" > "rendezett.txt"
    x := a < b                                   # ez összehasonlítás (lásd lent)
```
| jel | jelentés (mint a bash-ban) |
|---|---|
| `kif > f` | a kimenet (1) a fájlba; a fájl létrejön vagy kiürül |
| `kif >> f` | a kimenet a fájl végére; a fájl szükség esetén létrejön |
| `kif < f` | a bemenet (0) a fájlból (`io.sor()`, `io.olvas_nyers()`, külső programok) |
| `kif 2> f`, `kif 2>> f` | a hibakimenet (2) a fájlba: felülírás / hozzáfűzés |

- **mikor átirányítás:** ha egy kifejezés-utasítás (pl. függvényhívás) után közvetlenül
  átirányító jel áll. Minden más helyen – `x := a < b`, `x = a > b`, `if a > b`, `return a < b`,
  argumentumban, zárójelben – a `<` és a `>` összehasonlítás, mint eddig
- a `>>` két `>` szóköz nélkül, a `2>` a `2` és a `>` szóköz nélkül (a `2 >` nem átirányítás)
- a cél tetszőleges `string` kifejezés (`ki + ".txt"`, `ut("napló")`); a célok balról jobbra,
  az utasítás előtt értékelődnek ki (a bash is előbb nyitja meg a fájlokat); több átirányítás
  közül ugyanarra a leíróra az utolsó érvényes
- a leíró szintjén történik (`dup2`), így minden kiírás – `io.print`, `io.kiir`, `io.hibat_ir`,
  `io.ir_nyers` – és az utasítás közben a terminálra indított külső program (`rendszer.futtat`)
  is a fájlt látja (az `indit` és a `kimenet` saját be- és kimenetet ad, arra nem hat; a
  `kimenet` hibakimenete viszont követi a `2>`-t)
- az utasítás végén – akkor is, ha a `try` vagy a `return` korábban kilép a függvényből, vagy ha
  egy `rendszer.vedett` feladat futásidejű hibával leáll – a régi leíró visszaáll
- ha a fájl nem nyitható meg: futásidejű hiba a sor számával
  (`az átirányítás nem sikerült: ki/x.txt: nincs ilyen fájl vagy könyvtár`)
- értéket adó kifejezés eredménye eldobódik (`T!` itt sem dobható el csendben: `try` kell elé);
  ha az értékre szükség van, a hívott függvény írja ki, vagy egy modulváltozóba tegye
- folyamatszintű: amíg az átirányított utasítás fut (például egy `await` közben), a többi feladat
  kiírása is a fájlba kerül; egymásba ágyazni egy feladaton belül szabad (a függvény, amit
  átirányítva hívunk, maga is átirányíthat)
- GPU- és BPF-kódban nem használható (fordítási hiba: „átirányítás (>, >>, <, 2>)”)
- nincs (még): `2>&1`, `&>`, `<<` (here-dokumentum), átirányítás értékadásban

## Operátorok (precedencia alacsonytól magasig)
| szint | operátorok |
|---|---|
| 1 | `or` (rövidzáras, `bool`) |
| 2 | `and` (rövidzáras, `bool`) |
| 3 | `not` (`bool`) |
| 4 | `== !=` (bármely azonos típusra), `< <= > >=` (számok, `string`, `atom`); nem láncolható (egy kifejezés-utasítás után a `>` / `>>` / `<` / `2>` átirányítás – lásd: Átirányítás) |
| 4½ | `\|>` pipe (3.5): `x \|> f(a)` = `f(x, a)`, balról jobbra láncolható – lásd: Elixirből átvett elemek |
| 5 | `+ -`, körbeforduló `+% -%` (számtípusok) |
| 6 | `* / %`, körbeforduló `*%` (egész: osztás nulla felé kerekít, nullával osztva futásidejű hiba; lebegőpontos: IEEE szerint) |
| 7 | egyoperandusú `-` |
| 8 | hívás `f(...)`, mező `x.m`, index `xs[i]`, `modul.nev`, pont-szintaxis `x.f(...)` |

## Beépített függvények
- `io.print(x)` – kiír egy értéket sortöréssel (`use io` vagy `use io (print)` szükséges);
  `float` legfeljebb 15 értékes jeggyel, egész értéknél `.0`-val (`3.0`);
  lista és rekord olvasható alakban (`[1, 2]`, `Pont(x: 1.0, y: 2.0)`)
- `int(x)`, `float(x)`, `string(x)` – típusátváltás
- `len(x)` – lista, string vagy szótár hossza
- `io.argumentumok()` – a parancssori argumentumok `[string]`-ként (a program neve nélkül)
- `io.kilep(kod)` – a program azonnali befejezése a megadott kilépési kóddal
- `io.kiir(szoveg)` – kiírás sortörés nélkül, azonnal megjelenik (prompt, folyamatjelző)
- `io.hibat_ir(szoveg)` – egy sor a szabványos hibakimenetre
- `io.olvas_nyers()` – `Task[bajtok]`: a szabványos bemenet egésze; `io.ir_nyers(b)` – bájtok a kimenetre, változatlanul
- `xs.push(v)`, `xs.pop()` – lista végének bővítése / elvétele
- `xs.each(f)`, `xs.map(f)`, `xs.filter(f)`, `xs.reduce(kezdo, f)` – lásd: Listafüggvények

## Tesztelés
A tesztek a forrásban, a tesztelt kód mellett élnek: modulszinten `test "név"` és egy behúzott blokk.
```
fn dupla(x: int) -> int
    return x * 2

test "duplázás"
    assert dupla(4) == 8
    assert dupla(0) == 0, "a nulla duplája nulla"

test "fájl olvasása"
    s := try await fajl.olvas("adat.txt")     # a hiba elbuktatja a tesztet
    assert len(s) > 0
```
- `aurela teszt fájl.aur` a fájl tesztjeit futtatja; `aurela teszt könyvtár` a könyvtár összes
  tesztet tartalmazó `.aur` fájljáét (a modulok gyökere ekkor a megadott könyvtár); cél nélkül az
  aktuális könyvtárét. `--szuro szöveg`: csak azok a tesztek, amelyek neve tartalmazza a szöveget.
  A kilépési kód 0, ha minden teszt sikeres, különben 1
- a tesztblokk a saját moduljában van, ezért a privát függvényeket és a modulváltozókat is eléri
- a törzs úgy viselkedik, mint egy `-> !` típusú `async fn`: használható benne `try` és `await`;
  a teszt elbukik, ha hibával tér vissza, ha egy `assert` nem teljesül, vagy ha futásidejű hiba történik
- `assert feltétel [, "üzenet"]`: csak tesztblokkban, és ott is csak közvetlenül (lambdában nem).
  Sikertelen összehasonlításnál (`==`, `!=`, `<`, ...) a jelentés a sort és a két oldal értékét is kiírja
- minden teszt külön folyamatban fut: a modulváltozók tesztenként a kezdőértékükről indulnak, és egy
  futásidejű hiba csak a saját tesztjét buktatja el
- az `aurela build` és az `aurela run` a tesztblokkokat nem fordítja le (típusellenőrzés sincs
  rajtuk); teszteléskor pedig a program `main` függvénye nem fut le
- a `test` és az `assert` nem foglalt szó: a `test` csak modulszinten, szöveg előtt, az `assert`
  csak tesztblokkban kap külön jelentést

## Eszközök
- `aurela` (argumentum nélkül) – **interaktív mód** (3.5.1), mint a `python`: `aurela>` prompt,
  utasítás, kifejezés (az értéke kiíródik: `1 + 2` → `3`) és definíció (`fn`, `record`, `enum`,
  `const`, `use`); a blokkot üres sor zárja. A `print` alapból elérhető. Parancsok: `.sugo`,
  `.forras`, `.ment f.aur`, `.betolt f.aur`, `.vissza`, `.torol`, `.kilep` (vagy Ctrl+D).
  Sorszerkesztés: nyilak (fel / le: előzmények, `~/.aurela_elozmeny`), Home / End, Del, Tab,
  Ctrl+A / E / K / U / W; a blokk soraiban a behúzás magától kitöltődik.
  Működése: minden bevitelnél a munkamenet egésze (a definíciók modulszinten, az utasítások egy
  `main`-ben) újrafordul és lefut, a kimenetből csak az új utasításé látszik – a korábbi
  utasítások mellékhatásai (fájlírás, külső program) tehát megismétlődnek. Hibás vagy hibával
  kilépő utasítás nem kerül a munkamenetbe; azonos nevű definíció felülírja a régit; a Ctrl+C
  csak a futó programot állítja le. Csőből olvasva prompt nélkül fut (`aurela < parancsok.txt`).
- `aurela uj <projekt>` – új projekt: `main.aur` egy függvénnyel és tesztblokkal, `README.md`
- `aurela bevezeto` – a bevezető (`docs/bevezeto.md`); `aurela doksi` – ez a leírás
- `aurela mer [fájl | könyvtár]… [--ismetles N] [--ment f] [--osszevet f] [--fordito aurela]` –
  **mérőkészlet**: a programok fordítása és többszöri futtatása, a legjobb idő; mentés és
  összevetés egy korábbi méréssel (a 10%-nál nagyobb lassulást jelzi)
- `aurela frissit [könyvtár]` – az `aurela.toml` git-függőségeinek újrafeloldása (`aurela.lock`)
- `aurela fmt [fájl | könyvtár]… [--ellenoriz]` – **formázó**: blokkonként 4 szóközös behúzás, a
  zárójeles folytatósorok a zárójelmélység szerint, szóközök a műveleti jelek, vesszők és
  kettőspontok körül, legfeljebb egy üres sor egymás után. A szövegekhez és a megjegyzésekhez
  nem nyúl. Biztonságos: ha a formázott szöveg tokenjei eltérnének az eredetiétől, a fájl
  változatlan marad. `--ellenoriz`: csak kiírja, mi változna (kilépési kód: 1)
- `aurela doksi <fájl | könyvtár>… [-o ki.md]` – **dokumentáció**: a modulok nyilvános felülete
  Markdownban. A modul leírása a fájl eleji megjegyzésblokk, egy elemé a közvetlenül fölötte
  álló megjegyzés (a megjegyzésben két szóközzel behúzott sorok kódpéldák); a rekordok a
  mezőikkel együtt. Argumentum nélkül az `aurela doksi` ezt a nyelvleírást mutatja
- `aurela lsp` – **nyelvi szerver** (LSP, stdio): diagnosztika (a fordító első hibája, a még
  nem mentett szövegre is), szimbólumlista, ugrás a definícióra (más modulba is), súgó (az
  aláírás és a dokumentációs megjegyzés), formázás. Beállítás pl. Neovimben:
  `vim.lsp.start({ name = "aurela", cmd = { "aurela", "lsp" } })` az `aurela` fájltípusra;
  Helixben a `languages.toml`-ban `language-server = { command = "aurela", args = ["lsp"] }`

## Statikus binárisok
`aurela build --statikus prog.aur`: statikus, musl libc-vel szerkesztett bináris, amely megosztott
könyvtár nélkül fut (initramfs, rendszerprogramok). A fordításhoz `musl-clang` vagy `musl-gcc` kell
(az `AURELA_STATIKUS_CC` változóval más fordító is megadható); az nxcc és az LTO ilyenkor nem vesz
részt. A `--statikus` a `debug` profillal nem használható. Más gépre vagy virtuális gépbe szánt
programhoz add meg a `--hordozhato` kapcsolót is. Statikus binárisban a `gpu.map` / `gpu.reduce`
mindig a CPU-szálakon fut (nincs mód az OpenCL betöltésére), az eredmény ugyanaz.

### Önálló mód (kísérleti)
`aurela build --cel onallo prog.aur`: libc nélküli statikus bináris (x86-64 Linux). A program
csak a mag-futtatókörnyezetet kapja (ARC, szöveg, lista, szótár, rekord, felsorolt típus,
hibakezelés, `io.print`); a belépési pontot, a rendszerhívásokat, a memóriafoglalót, a pufferelt
kiírást és a számok szöveggé alakítását (pontos `%g`) maga a bináris tartalmazza
(`runtime/onallo.c`). A „hello” így ~29 KB.
- nem használható: async (`async fn`, `await`, feladat, csatorna), az `ido`, `fajl`, `rendszer`,
  `terminal`, `halo`, `gpu`, `bpf`, `memoria` modul, `extern`, és a libm-et igénylő `math`
  függvények (`sin`, `cos`, `tan`, `ln`, `exp`, `hatvany`); a fordító ezeket megnevezi
- a `math.gyok`, `lefele`, `felfele`, `kerekit`, `min`, `max`, `abs`, `veletlen` működik
- a szövegből olvasott lebegőpontos szám (`tort()`) ritkán egy egységnyivel eltérhet a pontosan
  kerekítettől; a kis- és nagybetűsítés az ASCII, a Latin-1 és a Latin bővített A betűire terjed ki
- sok nagy foglalásnál lassabb lehet a libc-s változatnál (egyszerű foglaló)

## Futásidejű hibák
Határon kívüli index, üres listán hívott `pop()`, hiányzó szótárkulcs, egész osztás vagy maradék
nullával (`a / 0`, `a % 0`), a legkisebb `int` osztása -1-gyel és a `main`-ben `try`-jal
továbbadott hiba esetén a program a hiba helyének (sor) kiírásával, 1-es kilépési kóddal leáll.
Konstans kifejezésben a nullával osztás fordítási hiba. A lebegőpontos osztás nem hiba
(`1.0 / 0.0` végtelen).

### Védett feladat
`rendszer.vedett(munka(x))` – az async függvény feladata védetten indul: a benne (vagy az általa
hívott függvényekben) történő futásidejű hiba nem állítja le a programot, hanem a feladat
hibaértékkel fejeződik be. Az eredmény `Task[T!]` (ha a függvény már `T!`-t ad, az marad):
```
async fn feldolgoz(sorok: [string]) -> int
    return sorok[10].egesz() else => 0       # határon kívüli index: futásidejű hiba

fn main()
    n := await rendszer.vedett(feldolgoz(xs)) else e =>
        print(e)          # futásidejű hiba (2. sor): index a határon kívül: 10 (a lista hossza: 3)
        -1
```
- csak async függvény közvetlen hívása adható át (a feladatot védetten kell elindítani)
- a hiba üzenete ugyanaz, amit a program leállásakor kiírna (a sor számával)
- a hiba helyén tartott modulállapot-zár felszabadul; a hibáig elvégzett módosítások megmaradnak
- a hiba pillanatában élő, még el nem engedett objektumok memóriája nem szabadul fel
- a védelem a feladat saját futására vonatkozik: az általa indított további feladatoké külön
- a veremtúlcsordulás nem védhető ki (a védőlap a folyamatot állítja le)

Szivárgáskereséshez: `AURELA_DEBUG_ARC=1` környezeti változóval a program kilépéskor kiírja
az élő objektumok számát (a modulváltozókban tárolt objektumok a program végéig élnek).

## Nyitott kérdések (a 3.x-re halasztva)
A 3.0-ig tervezett kérdések lezárultak (nullával osztás, összetett hibák, enum / match, csatornák,
async lambda, GPU zip és f32, rekordok a GPU-n, modul-inicializálás, függőségek, megkötések). Ami
szándékosan későbbre marad:
- **3.x – GPU**: adatok GPU-n tartása több művelet között (most minden hívás oda-vissza másol);
  rekord mint a GPU-függvény eredménye
- **3.x – generikusok**: saját megkötés (interfész), generikus felsorolt típus
- **3.x – csomagok**: központi csomagjegyzék és verziótartományok (most git-cím + ág / címke /
  commit, zárolva)
