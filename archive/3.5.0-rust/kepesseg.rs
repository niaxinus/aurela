//! Képesség-ellenőrző: a fordító minden függvényhez feljegyzi, milyen képességeket használ
//! (heapfoglalás, lebegőpontos szám, modulváltozó, async, nem korlátos ciklus, …) és hol, meg
//! hogy kit hív. Minden fordítási cél (GPU, BPF) egy tiltólista erre a készletre; az ellenőrzés a
//! belépési pontból a hívási gráfon halad, a rekurziót is felismeri.
//!
//! A feljegyzés a típusellenőrzőben történik (`FnChecker::feljegyez`), mert ott még ismert a
//! forrás helye: a megsértett korlát a sorával és az okával együtt jelenik meg.

use std::collections::{HashMap, HashSet};

use crate::error::Pos;
use crate::tast::*;

#[derive(Debug, Clone, PartialEq, Eq, Hash)]
pub enum Kepesseg {
    /// heapen élő érték (a fajtája: string, lista, szótár, rekord, closure …)
    Heap(&'static str),
    Lebegopontos,
    /// fix szélességű egész (u8 … u64, i8 … i32)
    FixSzam,
    /// packed record értéke
    Csomag,
    /// (nem packed) rekord értéke: olvasható (a GPU-n is), de a BPF-ben nem élhet
    Rekord,
    /// rekord létrehozása (a GPU-n nincs hová foglalni; a BPF-ben a packed record a veremben él)
    RekordKeszites,
    /// rekordok összehasonlítása (`==`, `!=`): futtatókörnyezeti művelet
    RekordOsszevetes,
    /// modulváltozó olvasása vagy írása
    ModulAllapot,
    /// BPF-map elérése
    BpfMap,
    /// async függvény, await, feladat
    Async,
    Kiiras,
    /// a standard kimenet / bemenet / hibakimenet átirányítása (`>`, `>>`, `<`, `2>`)
    Atiranyitas,
    /// beépített futtatókörnyezeti függvény (a neve)
    Rendszer(String),
    /// C-függvény hívása vagy nyers mutató
    Kulso,
    /// függvényérték (closure) hívása
    FuggvenyErtek,
    /// nem korlátos ciklus (a fajtája)
    NemKorlatosCiklus(&'static str),
    /// rekordmező írása (`p.x = …`)
    MezoIras,
    /// atom (3.5): futtatókörnyezeti objektum (a GPU-n és a BPF-ben nincs)
    Atom,
    /// BPF-környezet (`bpf.Xdp`, `bpf.Tracepoint`) vagy BPF-művelet: csak BPF-kódban
    BpfKorny,
    /// a futó folyamat adatai (`bpf.pid()`): csak nyomkövető (tracepoint) programban
    BpfFolyamat,
}

impl Kepesseg {
    pub fn leiras(&self) -> String {
        match self {
            Kepesseg::Heap(mi) => format!("{} (heapfoglalás)", mi),
            Kepesseg::Lebegopontos => "lebegőpontos szám".into(),
            Kepesseg::FixSzam => "fix szélességű szám (u8 … i32)".into(),
            Kepesseg::Csomag => "packed record".into(),
            Kepesseg::Rekord => "rekord (heapfoglalás)".into(),
            Kepesseg::RekordKeszites => "rekord létrehozása".into(),
            Kepesseg::RekordOsszevetes => "rekordok összehasonlítása".into(),
            Kepesseg::ModulAllapot => "modulváltozó használata".into(),
            Kepesseg::BpfMap => "BPF-map".into(),
            Kepesseg::Async => "async művelet (async fn, await, feladat)".into(),
            Kepesseg::Kiiras => "kiírás (print)".into(),
            Kepesseg::Atiranyitas => "átirányítás (>, >>, <, 2>)".into(),
            // a futtatókörnyezeti név (`math_veletlen_egesz`) a forrásbeli alakjában (`math.veletlen_egesz`)
            Kepesseg::Rendszer(nev) => format!("a(z) '{}' beépített függvény", nev.replacen('_', ".", 1)),
            Kepesseg::Kulso => "C-függvény vagy nyers mutató".into(),
            Kepesseg::FuggvenyErtek => "függvényérték hívása".into(),
            Kepesseg::NemKorlatosCiklus(mi) => format!("nem korlátos ciklus ({})", mi),
            Kepesseg::MezoIras => "rekordmező írása".into(),
            Kepesseg::Atom => "atom (futtatókörnyezeti objektum)".into(),
            Kepesseg::BpfKorny => "BPF-környezet (bpf.Xdp, bpf.Tracepoint, bpf.Lsm) vagy BPF-művelet".into(),
            Kepesseg::BpfFolyamat => "a futó folyamat adata (bpf.pid, bpf.uid)".into(),
        }
    }
}

/// Egy függvény képességei: az első előfordulások (helyükkel) és a hívott függvények.
#[derive(Debug, Default)]
pub struct FnKep {
    pub modul: usize,
    pub elemek: Vec<(Kepesseg, Pos)>,
    pub hivasok: Vec<(String, Pos)>,
}

impl FnKep {
    pub fn uj(modul: usize) -> Self {
        FnKep { modul, ..Default::default() }
    }

    /// Új képesség feljegyzése (csak az első előfordulás számít).
    pub fn felvesz(&mut self, k: Kepesseg, pos: Pos) {
        if !self.elemek.iter().any(|(m, _)| *m == k) {
            self.elemek.push((k, pos));
        }
    }

    pub fn hiv(&mut self, func: &str, pos: Pos) {
        if !self.hivasok.iter().any(|(f, _)| f == func) {
            self.hivasok.push((func.to_string(), pos));
        }
    }
}

/// Fordítási cél: mely képességek tiltottak benne.
#[derive(Debug, Clone, Copy, PartialEq)]
pub enum Cel {
    Gpu,
    /// BPF-program; `nyomkoveto`: tracepoint (ott a folyamat adatai is elérhetők)
    Bpf { nyomkoveto: bool },
    /// több szálon futó függvény (`par_map` / `par_filter` / `par_reduce`, 3.6): a CPU-n minden
    /// megengedett, ami determinisztikus és szálbiztos – foglalás, rekord, rekurzió igen;
    /// modulváltozó, kiírás, I/O, async, C-hívás és ismeretlen függvényérték hívása nem
    Parhuzamos,
}

/// A futtatókörnyezet tiszta (állapot és I/O nélküli) függvényei: ezek párhuzamosan is hívhatók.
fn tiszta_rendszer(nev: &str) -> bool {
    const ELOTAGOK: &[&str] = &["str_", "list_", "map_", "bajtok_", "atom_", "bit_", "math_", "par"];
    ELOTAGOK.iter().any(|e| nev.starts_with(e)) && !nev.starts_with("math_veletlen")
}

impl Cel {
    pub fn tiltott(self, k: &Kepesseg) -> bool {
        use Kepesseg::*;
        match self {
            Cel::Parhuzamos => match k {
                ModulAllapot | Kiiras | Atiranyitas | Async | Kulso | BpfMap | BpfKorny | BpfFolyamat | FuggvenyErtek => true,
                Rendszer(nev) => !tiszta_rendszer(nev),
                _ => false,
            },
            // a GPU-n a rekord csak a lista eleme (vagy annak továbbadott része) lehet: olvasható,
            // de nem hozható létre
            Cel::Gpu => !matches!(k, Lebegopontos | NemKorlatosCiklus(_) | FixSzam | Csomag | Rekord),
            Cel::Bpf { nyomkoveto } => match k {
                FixSzam | Csomag | BpfMap | BpfKorny | RekordKeszites => false,
                BpfFolyamat => !nyomkoveto,
                _ => true,
            },
        }
    }
}

/// A megsértett korlát: hol (modul, hely), mi, és melyik hívásláncon át.
#[derive(Debug)]
pub struct Sertes {
    pub modul: usize,
    pub pos: Pos,
    pub ok: String,
    /// a belépési ponttól a sértő függvényig (rövid nevek)
    pub lanc: Vec<String>,
}

impl Sertes {
    /// „ (hívásláncon át: a → b)”, ha a sértés nem a belépési pontban van
    pub fn lanc_szoveg(&self) -> String {
        if self.lanc.len() < 2 {
            String::new()
        } else {
            format!(" (hívásláncon át: {})", self.lanc.join(" → "))
        }
    }
}

/// `main.f.lambda0` → `lambda0`, `geo.f` → `f`
pub fn rovid(symbol: &str) -> &str {
    symbol.rsplit('.').next().unwrap_or(symbol)
}

/// A belépési pontból elérhető függvények ellenőrzése a cél tiltólistájával.
pub fn ellenoriz(tabla: &HashMap<String, FnKep>, belepo: &str, cel: Cel) -> Result<(), Sertes> {
    let mut kesz = HashSet::new();
    let mut verem = Vec::new();
    bejar(tabla, belepo, cel, &mut verem, &mut kesz)
}

fn bejar(
    tabla: &HashMap<String, FnKep>,
    symbol: &str,
    cel: Cel,
    verem: &mut Vec<String>,
    kesz: &mut HashSet<String>,
) -> Result<(), Sertes> {
    if kesz.contains(symbol) {
        return Ok(());
    }
    let Some(kep) = tabla.get(symbol) else { return Ok(()) };
    verem.push(symbol.to_string());
    let lanc = |verem: &Vec<String>| verem.iter().map(|s| rovid(s).to_string()).collect::<Vec<_>>();
    if let Some((k, pos)) = kep.elemek.iter().find(|(k, _)| cel.tiltott(k)) {
        return Err(Sertes { modul: kep.modul, pos: *pos, ok: k.leiras(), lanc: lanc(verem) });
    }
    for (hivott, pos) in &kep.hivasok {
        // a CPU-n a rekurzió megengedett: a már bejárás alatt álló függvényt nem kell újra nézni
        if cel == Cel::Parhuzamos && verem.iter().any(|s| s == hivott) {
            continue;
        }
        if verem.iter().any(|s| s == hivott) {
            return Err(Sertes {
                modul: kep.modul,
                pos: *pos,
                ok: format!("rekurzió ('{}' önmagát hívja)", rovid(hivott)),
                lanc: lanc(verem),
            });
        }
        bejar(tabla, hivott, cel, verem, kesz)?;
    }
    verem.pop();
    kesz.insert(symbol.to_string());
    Ok(())
}

/// Azok a függvények, amelyek (közvetlenül vagy hívással) BPF-környezetet használnak: ezek csak
/// BPF-kódban futhatnak, a natív kódgenerátor kihagyja őket.
pub fn csak_bpf(tabla: &HashMap<String, FnKep>) -> HashSet<String> {
    let mut halmaz: HashSet<String> = tabla
        .iter()
        .filter(|(_, k)| k.elemek.iter().any(|(e, _)| *e == Kepesseg::BpfKorny))
        .map(|(s, _)| s.clone())
        .collect();
    loop {
        let uj: Vec<String> = tabla
            .iter()
            .filter(|(s, k)| !halmaz.contains(*s) && k.hivasok.iter().any(|(h, _)| halmaz.contains(h)))
            .map(|(s, _)| s.clone())
            .collect();
        if uj.is_empty() {
            return halmaz;
        }
        halmaz.extend(uj);
    }
}

/// Egy kifejezés közvetlen képességei (a részkifejezéseiét a típusellenőrző külön jegyzi fel).
pub fn kifejezes(e: &TExpr, packed: &dyn Fn(RecordId) -> bool) -> Vec<Kepesseg> {
    use Kepesseg::*;
    let mut ki = Vec::new();
    if let TExprKind::Bpf(BpfOp::Olvas(_), _) = &e.kind {
        // a csomagból olvasott rekord: a T! itt nem heapobjektum, csak az else ágazik el
        ki.push(BpfKorny);
        return ki;
    }
    // előbb a típus szerinti ok (pl. heapfoglalás), aztán a művelet szerinti: a hibaüzenet így a
    // lényeget mondja ("bájtsor (heapfoglalás)", nem a futtatókörnyezeti függvény nevét)
    match &e.ty {
        Ty::Str => ki.push(Heap("string")),
        Ty::Atom => ki.push(Kepesseg::Atom),
        Ty::List(_) => ki.push(Heap("lista")),
        Ty::Map(..) => ki.push(Heap("szótár")),
        Ty::Bajtok => ki.push(Heap("bájtsor")),
        Ty::Tuple(_) => ki.push(Heap("ennes")),
        Ty::Enum(..) => ki.push(Heap("felsorolt típus")),
        Ty::Fn(..) => ki.push(Heap("függvényérték (closure)")),
        Ty::Task(_) => ki.push(Async),
        Ty::Csatorna(_) => ki.push(Heap("csatorna")),
        Ty::Fallible(..) => ki.push(Heap("hibaérték (T!)")),
        Ty::Record(id, _) if packed(*id) => ki.push(Csomag),
        Ty::Record(..) => ki.push(Rekord),
        Ty::Float | Ty::F32 => ki.push(Lebegopontos),
        Ty::Fixed(_) => ki.push(FixSzam),
        Ty::Mutato => ki.push(Kulso),
        Ty::BpfKorny(_) | Ty::BpfUt | Ty::BpfGyuru(..) => ki.push(BpfKorny),
        Ty::Int | Ty::Bool | Ty::Void | Ty::Unknown => {}
    }
    match &e.kind {
        TExprKind::Bpf(op, _) => {
            ki.push(BpfKorny);
            if matches!(op, BpfOp::Pid | BpfOp::Uid) {
                ki.push(BpfFolyamat);
            }
        }
        TExprKind::Global(_) => ki.push(ModulAllapot),
        TExprKind::Print(_) => ki.push(Kiiras),
        TExprKind::KulsoHivas { .. } => ki.push(Kulso),
        TExprKind::Await(_) | TExprKind::Spawn { .. } => ki.push(Async),
        // `FajlLetezik` → `fajl_letezik` (a leírásban: 'fajl.letezik')
        TExprKind::Builtin(b, _) => {
            let mut nev = String::new();
            for (i, c) in format!("{:?}", b).chars().enumerate() {
                if c.is_uppercase() && i > 0 {
                    nev.push('_');
                }
                nev.extend(c.to_lowercase());
            }
            ki.push(Rendszer(nev))
        }
        TExprKind::RtCall { func, .. } => {
            if func.starts_with("bpf_map_") {
                ki.push(BpfMap);
            } else if *func == "bpf_gyuru_kuld" {
                // a gyűrűpufferbe csak a kernelbeli program ír
                ki.push(BpfMap);
                ki.push(BpfKorny);
            } else if func.starts_with("math_") && !func.starts_with("math_veletlen") {
                // a math függvények: a float változatukat a típus jelzi
            } else {
                ki.push(Rendszer(func.to_string()));
            }
        }
        TExprKind::CallValue { .. } => ki.push(FuggvenyErtek),
        // lambdával / nevesített függvénnyel a hívott törzs ismert (a hívási gráfban él mutat rá);
        // változóban tárolt függvényértéknél nem
        TExprKind::ListOp { op, func, .. } => {
            if !matches!(func.kind, TExprKind::Closure { .. } | TExprKind::FnRef(_)) {
                ki.push(FuggvenyErtek);
            }
            if op.parhuzamos() {
                ki.push(Rendszer("par".into()));
            }
        }
        TExprKind::Gpu { .. } => ki.push(Rendszer("gpu".into())),
        TExprKind::Float(_) => ki.push(Lebegopontos),
        TExprKind::Record(id, _) if matches!(e.ty, Ty::Record(..)) => {
            if packed(*id) {
                ki.push(RekordKeszites);
            } else {
                ki.push(Heap("rekord"));
            }
        }
        TExprKind::Static(_) if matches!(e.ty, Ty::Record(..)) => ki.push(RekordKeszites),
        TExprKind::Binary(_, l, _, _) if matches!(l.ty, Ty::Record(..)) => ki.push(RekordOsszevetes),
        _ => {}
    }
    ki
}
