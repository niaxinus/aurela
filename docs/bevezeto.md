# Bevezetés az Aurelába

Ez a bevezető egy óra alatt végigvisz az Aurela alapjain, a végén egy több modulból álló,
tesztelt parancssori programmal. Nem kell hozzá előzetes Aurela-tudás, csak némi
programozási tapasztalat (bármilyen nyelven). A teljes nyelvleírás: `aurela doksi`.

A bevezető minden programja és parancsa automatikus próbán megy át (`cargo test`): ami itt áll,
az pontosan így fut. Érdemes a példákat begépelni vagy bemásolni, és közben kipróbálni egy-egy
változtatást.

**Tartalom**
1. Telepítés és az első program (5 perc)
2. Alapok: változók, függvények, vezérlés (10 perc)
3. Listák, szótárak, függvényértékek (10 perc)
4. Rekordok és felsorolt típusok (5 perc)
5. Hibakezelés (5 perc)
6. Modulok és tesztek – a szógyakoriság-számláló (20 perc)
7. Fájlok és aszinkron műveletek (5 perc)
8. Eszközök és a következő lépések

---

## 1. Telepítés és az első program

Az Aurela-fordító Rustban készült, és LLVM-en át natív kódot állít elő; a géphez `clang` kell.
A forrásból:

```
cargo build --release          # a fordító: target/release/aurela
./telepit.sh                   # ~/.cargo/bin/aurela (a PATH-ban)
```

Az első program (`hello.aur`):

```aurela
# fájl: hello.aur
use io (print)

fn main()
    print("Szia, Aurela!")
```

```sh
aurela run hello.aur
```

```kimenet
Szia, Aurela!
```

Néhány dolog már itt látszik:
- a blokkokat a **behúzás** jelöli (4 szóköz), nincs kapcsos zárójel és pontosvessző;
- `use io (print)`: a beépített `io` modulból a `print` függvényt név szerint is használjuk
  (enélkül `io.print` lenne);
- a program belépési pontja a `main` függvény.

Az `aurela run` lefordítja és elindítja a programot. Önálló binárist az `aurela build` készít:
`aurela build hello.aur -o hello`, majd `./hello`.

## 2. Alapok: változók, függvények, vezérlés

```aurela
# fájl: alapok.aur
use io (print)

# függvény: paraméterek típussal, a visszatérési típus a nyíl után
fn negyzet(x: int) -> int
    return x * x

fn osztalyzat(pont: int) -> string
    if pont >= 90
        return "jeles"
    elif pont >= 75
        return "jó"
    else
        return "javítandó"

fn main()
    nev := "Aurela"               # := új változó, a típusa kikövetkeztetett (string)
    ev: int = 2026                # a típus ki is írható
    pi := 3.14159                 # float
    print($"{nev} {ev}, pi ≈ {pi}")   # $"…": szövegbe ágyazott kifejezés

    for i in 1..4                 # 1, 2, 3 (a felső határ nem számít bele)
        print($"{i} négyzete: {negyzet(i)}")

    n := 27
    lepes := 0
    while n != 1                  # a Collatz-sorozat
        if n % 2 == 0
            n = n / 2             # = értékadás meglévő változónak
        else
            n = 3 * n + 1
        lepes = lepes + 1
    print($"27-ből {lepes} lépés")

    print(osztalyzat(93) + ", " + osztalyzat(60))
    print(string(ev) + " " + string(pi > 3.0))   # átalakítás szöveggé
```

```sh
aurela run alapok.aur
```

```kimenet
Aurela 2026, pi ≈ 3.14159
1 négyzete: 1
2 négyzete: 4
3 négyzete: 9
27-ből 111 lépés
jeles, javítandó
2026 true
```

**Típusok.** `int` (64 bites egész), `float`, `bool`, `string` (UTF-8), listák (`[int]`),
szótárak (`{string: int}`), rekordok és felsorolt típusok. A számtípusok nem keverednek
csendben: `1 + 2.5` fordítási hiba, `float(1) + 2.5` helyes. A fix szélességű egészek
(`u8` … `u64`, `i8` … `i32`) túlcsordulása és a nullával osztás futásidejű hiba, a sor
megnevezésével (körbeforduló művelet: `+%`, `-%`, `*%`).

Próbáld ki: írd át a `negyzet(i)` hívást `negyzet(1.5)`-re. A fordító megmondja, melyik sorban,
melyik oszlopban mi a baj, és mit vár helyette.

## 3. Listák, szótárak, függvényértékek

```aurela
# fájl: gyujtemenyek.aur
use io (print)

fn main()
    szamok := [5, 3, 8, 1]
    szamok.push(13)                       # bővítés helyben
    print(szamok)
    print($"{len(szamok)} elem, az első {szamok[0]}, rendezve: {szamok.rendez()}")

    # függvényértékek (lambdák) és listafüggvények
    parosak := szamok.filter(x => x % 2 == 0)
    dupla := szamok.map(x => x * 2)
    osszeg := szamok.reduce(0, (a, x) => a + x)
    print($"páros: {parosak}, dupla: {dupla}, összeg: {osszeg}")

    # szótár: a bejárás a beszúrás sorrendjében
    arak := {"alma": 300, "körte": 450}
    arak["szilva"] = 520
    arak["alma"] = 320
    for gyumolcs, ar in arak
        print($"{gyumolcs}: {ar} Ft")
    print(arak.kap("barack", 0))          # hiányzó kulcsnál az alapérték

    # a szövegek is gyűjtemények
    mondat := "az alma nem esik messze a fájától"
    szavak := mondat.darabol(" ")
    print($"{len(szavak)} szó, nagybetűvel: {mondat.nagybetus()}")
```

```sh
aurela run gyujtemenyek.aur
```

```kimenet
[5, 3, 8, 1, 13]
5 elem, az első 5, rendezve: [1, 3, 5, 8, 13]
páros: [8], dupla: [10, 6, 16, 2, 26], összeg: 30
alma: 320 Ft
körte: 450 Ft
szilva: 520 Ft
0
7 szó, nagybetűvel: AZ ALMA NEM ESIK MESSZE A FÁJÁTÓL
```

**Értékszemantika.** A lista, a szótár és a rekord úgy viselkedik, mint egy szám: ha egy
változót egy másiknak adsz, vagy átadod egy függvénynek, a másolatot kapja, és az eredeti nem
változik. (A fordító valójában nem másol, amíg nem muszáj: a másolás csak az első írásnál
történik meg.)

**Pont-szintaxis.** `szamok.rendez()` ugyanaz, mint `rendez(szamok)`: bármely függvény hívható
így az első argumentumán. A saját függvényeidre is működik.

## 4. Rekordok és felsorolt típusok

```aurela
# fájl: alakzatok.aur
use io (print)
use math

record Pont
    x: float
    y: float

# felsorolt típus: a változatoknak saját adatuk lehet
enum Alakzat
    Kor(kozep: Pont, sugar: float)
    Teglalap(sarok: Pont, szel: float, mag: float)
    Ures

fn terulet(a: Alakzat) -> float
    match a
        Kor(_, r) => return math.PI * r * r
        Teglalap(_, sz, m) => return sz * m
        Ures => return 0.0

fn tav(p: Pont, q: Pont) -> float
    dx := p.x - q.x
    dy := p.y - q.y
    return math.gyok(dx * dx + dy * dy)

fn main()
    o := Pont(x: 0.0, y: 0.0)
    p := Pont(x: 3.0, y: 4.0)
    print(p)
    print(o.tav(p))                         # pont-szintaxis: tav(o, p)
    alakzatok := [Alakzat.Kor(o, 1.0), Alakzat.Teglalap(p, 2.0, 3.0), Alakzat.Ures]
    for a in alakzatok
        print(a.terulet())
```

```sh
aurela run alakzatok.aur
```

```kimenet
Pont(x: 3.0, y: 4.0)
5.0
3.14159265358979
6.0
0.0
```

A `match` **teljes** kell legyen: ha kihagysz egy változatot (töröld az `Ures` ágat), a fordító
megnevezi, melyik hiányzik.

## 5. Hibakezelés

Ami elromolhat (fájl, hálózat, szám beolvasása), az `T!` típusú értéket ad: vagy egy `T`-t,
vagy egy hibát. A hibát nem lehet észrevétlenül figyelmen kívül hagyni.

```aurela
# fájl: hibak.aur
use io (print)

# int! : egész szám vagy hiba
fn kor(szoveg: string) -> int!
    n := try szoveg.egesz()                 # try: hiba esetén azonnal továbbadja
    if n < 0 or n > 150
        return hiba($"nem életkor: {n}")
    return n

fn main()
    for s in ["42", "-3", "negyven"]
        k := kor(s) else e =>               # else: a hiba helyben kezelve
            print("hiba: " + e)
            continue
        print($"rendben: {k}")
```

```sh
aurela run hibak.aur
```

```kimenet
rendben: 42
hiba: nem életkor: -3
hiba: nem egész szám: "negyven"
```

A `try` csak `T!` visszatérési típusú függvényben (és a `main`-ben) állhat. A futásidejű hibák
(határon kívüli index, nullával osztás) a sor megnevezésével állítják le a programot. Ha egy
feladatot el akarsz szigetelni ezektől, arra a `rendszer.vedett` való (lásd a nyelvleírást).

## 6. Modulok és tesztek – a szógyakoriság-számláló

Most egy valódi programot írunk: kiírja, mely szavak fordulnak elő a leggyakrabban egy
szövegfájlban. Két modulból áll: a `szavak` modul a logika (tesztekkel), a `main` a parancssori
felület.

**Egy fájl = egy modul.** A modul neve a fájl neve (vagy a `module név` sor); a `pub` jelöli,
mi látszik belőle kívülről. A modult a `use` tölti be, a fő fájl könyvtárából.

```aurela
# fájl: szoszamlalo/szavak.aur
# Szöveg szavakra bontása és a szavak gyakorisága.
module szavak

const ELVALASZTOK = " \n\t.,;:!?()\"'–-"

# A szöveg szavai kisbetűvel, írásjelek nélkül.
pub fn szavai(szoveg: string) -> [string]
    ki: [string] = []
    szo := ""
    for c in szoveg.kisbetus()
        if ELVALASZTOK.tartalmaz(c)
            if szo != ""
                ki.push(szo)
            szo = ""
        else
            szo = szo + c
    if szo != ""
        ki.push(szo)
    return ki

# Szavanként az előfordulások száma.
pub fn gyakorisag(szavak: [string]) -> {string: int}
    db: {string: int} = {}
    for sz in szavak
        db[sz] = db.kap(sz, 0) + 1
    return db

# A legfeljebb n leggyakoribb szó (egyenlőségnél ábécérendben).
pub fn leggyakoribb(db: {string: int}, n: int) -> [(string, int)]
    sorrend := db.kulcsok().rendez()
    ki: [(string, int)] = []
    for i in 0..n
        legjobb := ""
        for sz in sorrend
            if (legjobb == "" or db[sz] > db[legjobb]) and not ki.tartalmaz((sz, db[sz]))
                legjobb = sz
        if legjobb == ""
            break
        ki.push((legjobb, db[legjobb]))
    return ki

test "a szavak kisbetűsek, írásjelek nélkül"
    assert szavai("Alma, körte!  ALMA?") == ["alma", "körte", "alma"]
    assert szavai("") == []

test "a gyakoriság szavanként számol"
    db := gyakorisag(["a", "b", "a"])
    assert db["a"] == 2
    assert db["b"] == 1

test "a leggyakoribb szavak sorrendje"
    db := gyakorisag(szavai("c b a b c c"))
    assert leggyakoribb(db, 2) == [("c", 3), ("b", 2)]
    assert len(leggyakoribb(db, 10)) == 3
```

A `test "név"` blokkok a forrásban élnek, a program részei, de csak az `aurela teszt` fordítja
őket le; az `assert` sikertelenségnél kiírja a két oldal értékét. Minden teszt külön
folyamatban fut, így egy elszálló teszt sem viszi magával a többit.

```sh
aurela teszt szoszamlalo/szavak.aur
```

```kimenet
szoszamlalo/szavak.aur
  ok    a szavak kisbetűsek, írásjelek nélkül
  ok    a gyakoriság szavanként számol
  ok    a leggyakoribb szavak sorrendje

3 teszt: 3 sikeres, 0 hibás
```

Próbáld ki: rontsd el az egyik `assert`-et (pl. `db["a"] == 3`), és nézd meg az üzenetet.

A parancssori rész a fájl tartalmát olvassa be. A fájlművelet **aszinkron**: `Task`-ot ad, amelyre
az `await` vár; közben a program más feladatai futhatnak (a 7. részben bővebben).

```aurela
# fájl: szoszamlalo/main.aur
use io (print)
use fajl
use szavak

fn main()
    args := io.argumentumok()
    if len(args) == 0
        print("használat: szoszamlalo <fájl> [db]")
        io.kilep(2)
    n := 5
    if len(args) > 1
        n = args[1].egesz() else => 5
    szoveg := await fajl.olvas(args[0]) else e =>
        print("nem olvasható: " + e)
        io.kilep(1)
        return
    szavak_ := szavak.szavai(szoveg)
    db := szavak.gyakorisag(szavak_)
    print($"{len(szavak_)} szó, {len(db)} különböző")
    for par in szavak.leggyakoribb(db, n)
        (szo, hanyszor) := par
        print($"{hanyszor}  {szo}")
```

Egy mintaszöveg:

```szoveg
# fájl: minta.txt
Aki mer, az nyer. Aki nem mer, az nem nyer.
A bátraké a szerencse – mondta a nagymama, és mert.
```

```sh
aurela run szoszamlalo/main.aur minta.txt 4
```

```kimenet
19 szó, 12 különböző
3  a
2  aki
2  az
2  mer
```

Ha kész, készíts belőle binárist, és futtasd közvetlenül:

```sh
aurela build szoszamlalo/main.aur -o szoszamlalo/szoszamlalo
./szoszamlalo/szoszamlalo minta.txt 2
```

```kimenet
19 szó, 12 különböző
3  a
2  aki
```

A modulok mellé `aurela.toml` is tehető a projekt gyökerébe: további keresési utak és
függőségek (helyi könyvtár vagy git-cím, zárolt változattal) – lásd a nyelvleírás
„Keresési utak és aurela.toml” részét.

## 7. Fájlok és aszinkron műveletek

Az `async fn` hívása azonnal visszatér egy **feladattal** (`Task[T]`), a munka a háttérben fut;
az `await` megvárja az eredményt. Így több művelet futhat egyszerre:

```aurela
# fájl: parhuzamos.aur
use io (print)
use ido

async fn lassu_negyzet(x: int) -> int
    await ido.var(100)                  # 100 ms várakozás (nem foglalja a szálat)
    return x * x

fn main()
    kezdet := ido.most()
    feladatok := [lassu_negyzet(1), lassu_negyzet(2), lassu_negyzet(3)]
    eredmenyek := await ido.mind(feladatok)
    print(eredmenyek)
    eltelt := ido.most() - kezdet
    print($"egyszerre futottak: {eltelt < 250}")
```

```sh
aurela run parhuzamos.aur
```

```kimenet
[1, 4, 9]
egyszerre futottak: true
```

A három feladat együtt kb. 100 ms-ig tart, nem 300-ig. A fájl- és hálózati műveletek
(`fajl.olvas`, `halo.tcp_kapcsolodik` …) ugyanígy feladatot adnak. A feladatok közti
üzenetküldésre csatornák valók (`csatorna[T](n)`, `kuld`, `fogad`).

## 8. Eszközök és a következő lépések

| parancs | mire való |
|---|---|
| `aurela fmt [fájl …]` | a hivatalos formázás (csak akkor ír, ha a program jelentése nem változik) |
| `aurela teszt [fájl \| könyvtár]` | a `test` blokkok futtatása; `--szuro szöveg` |
| `aurela doksi` | a teljes nyelvleírás; `aurela doksi <modul.aur>` a modul `pub` felülete Markdownban |
| `aurela lsp` | nyelvi szerver a szerkesztőknek (hibák gépelés közben, ugrás a definícióra, súgó) |
| `aurela build --statikus` | statikus bináris (musl), megosztott könyvtár nélkül fut |
| `aurela mer` | futási idő mérése, mentett eredménnyel összevetve |
| `aurela uj <név>` | új projekt egy példaprogrammal és teszttel |

Szintaxiskiemelés: `editors/` (vim, kate, micro, sublime); a nyelvi szerver beállítása
Neovimhez és Helixhez a nyelvleírásban.

**Hová tovább** – a nyelvleírás (`aurela doksi`) fejezetei:
- *Generikus függvények és rekordok* (`fn legnagyobb[T: Rendezheto](xs: [T]) -> T`);
- *Aszinkron végrehajtás*, *Csatornák*, *Párhuzamosság*;
- *A rendszer modul*, *A halo modul*: külső programok, jelzések, TCP / UDP;
- *GPU*: `gpu.map(xs, f)` – ugyanaz az Aurela-függvény fut a videokártyán, vagy ha nincs,
  a CPU-szálakon;
- *BPF*: `@bpf("xdp")` – Aurela-kód a Linux kernelben (csomagszűrő, nyomkövetés, LSM);
- *Külső (C) függvények*: `unsafe module` és `extern`.

Teljes rendszer Aurelában: az **Aurela Linux** (`aurela-linux/`) initje, parancsértelmezője,
alapeszközei, csomagkezelője, tűzfala és telepítője is ezen a nyelven készült – jó olvasmány,
ha nagyobb programok szerkezetére vagy kíváncsi.
