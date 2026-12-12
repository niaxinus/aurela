//! Típusos AST: a típusellenőrző kimenete, a kódgenerátor bemenete.
//! Itt már minden kifejezésnek ismert a típusa, és minden név fel van oldva.

pub use crate::ast::{BinOp, UnOp};
use crate::error::Pos;

/// Program szintű rekordazonosító: index a `TProgram::records` vektorba.
pub type RecordId = usize;

/// Fix szélességű egész típus: u8, u16, u32, u64, i8, i16, i32 (az `int` a 64 bites előjeles).
#[derive(Debug, Clone, Copy, PartialEq, Eq, Hash)]
pub struct FixInt {
    pub bits: u32,
    pub signed: bool,
}

impl FixInt {
    pub fn from_name(s: &str) -> Option<FixInt> {
        let signed = s.starts_with('i');
        if !signed && !s.starts_with('u') {
            return None;
        }
        let bits: u32 = s[1..].parse().ok()?;
        let ok = if signed { matches!(bits, 8 | 16 | 32) } else { matches!(bits, 8 | 16 | 32 | 64) };
        ok.then_some(FixInt { bits, signed })
    }

    pub fn name(self) -> String {
        format!("{}{}", if self.signed { 'i' } else { 'u' }, self.bits)
    }

    /// LLVM-típus a műveletekhez (a tárolás mindig i64).
    pub fn ll(self) -> String {
        format!("i{}", self.bits)
    }

    /// A futtatókörnyezet hibaüzeneteinek kódja: bitszám * 2 + előjeles.
    pub fn kod(self) -> i64 {
        self.bits as i64 * 2 + self.signed as i64
    }

    pub fn min(self) -> i128 {
        if self.signed { -(1i128 << (self.bits - 1)) } else { 0 }
    }

    pub fn max(self) -> i128 {
        if self.signed { (1i128 << (self.bits - 1)) - 1 } else { (1i128 << self.bits) - 1 }
    }

    pub fn fits(self, v: i128) -> bool {
        v >= self.min() && v <= self.max()
    }

    /// Az érték normalizált 64 bites tárolt alakja (előjel nélküli típusnál nullával, előjelesnél
    /// előjellel kiterjesztve; az u64 nagy értékei negatív i64-mintaként).
    pub fn tarolt(self, v: i128) -> i64 {
        v as u64 as i64
    }

    /// A tárolt alak valódi értéke.
    pub fn ertek(self, tarolt: i64) -> i128 {
        if !self.signed && self.bits == 64 { tarolt as u64 as i128 } else { tarolt as i128 }
    }
}

#[derive(Debug, Clone, PartialEq)]
pub enum Ty {
    Int,
    Float,
    /// fix szélességű egész
    Fixed(FixInt),
    /// 32 bites lebegőpontos szám (double-ként tárolva, minden művelet után f32-re kerekítve)
    F32,
    /// bájtsor: elemenként egy bájt (u8), értékszemantikával
    Bajtok,
    /// nyers C-mutató (csak unsafe module-ban); nem referenciaszámlált
    Mutato,
    /// felsorolt típus (az azonosító a `TProgram::enums` indexe) és a neve
    Enum(usize, String),
    /// ennes: `(int, string)` (többértékű visszatérés)
    Tuple(Vec<Ty>),
    Bool,
    Str,
    /// atom (3.5): `:ok` – a neve az értéke; halhatatlan, stringszerű objektum
    Atom,
    Void,
    /// Rekord; a név csak a hibaüzenetekhez kell.
    Record(RecordId, String),
    List(Box<Ty>),
    /// Függvényérték (closure): paramétertípusok és visszatérési típus.
    Fn(Vec<Ty>, Box<Ty>),
    /// Háttérben futó feladat; `Task[Void]` a sima `Task`.
    Task(Box<Ty>),
    /// Érték vagy hiba: `T!` (a hiba szöveg, E = string) vagy `T!E` (összetett hiba, pl. egy enum);
    /// `Fallible(Void, _)` a `!`.
    Fallible(Box<Ty>, Box<Ty>),
    /// Szótár: kulcs- és értéktípus.
    Map(Box<Ty>, Box<Ty>),
    /// csatorna a feladatok között (`Csatorna[T]`)
    Csatorna(Box<Ty>),
    /// BPF-program környezete (`bpf.Xdp`, `bpf.Tracepoint`, `bpf.Lsm`): csak BPF-kódban létezik
    BpfKorny(BpfKorny),
    /// fájlútvonal a BPF-ben (`bpf.Ut`: veremre írt puffer és hossz)
    BpfUt,
    /// gyűrűpuffer a kernelből a vezérlő felé (`bpf.Gyuru[T]`, T packed record)
    BpfGyuru(RecordId, String),
    /// Csak várt típusban fordulhat elő: „bármi lehet, kikövetkeztetendő”
    /// (pl. a `map` lambdájának visszatérési típusa).
    Unknown,
}

impl Ty {
    /// `T!`: érték vagy szöveges hiba
    pub fn hibas(t: Ty) -> Ty {
        Ty::Fallible(Box::new(t), Box::new(Ty::Str))
    }

    pub fn name(&self) -> String {
        match self {
            Ty::Int => "int".into(),
            Ty::Float => "float".into(),
            Ty::Fixed(f) => f.name(),
            Ty::F32 => "f32".into(),
            Ty::Bajtok => "bajtok".into(),
            Ty::Mutato => "mutato".into(),
            Ty::Enum(_, n) => n.clone(),
            Ty::Tuple(xs) => format!("({})", xs.iter().map(|t| t.name()).collect::<Vec<_>>().join(", ")),
            Ty::Bool => "bool".into(),
            Ty::Str => "string".into(),
            Ty::Atom => "atom".into(),
            Ty::Void => "semmi".into(),
            Ty::Record(_, name) => name.clone(),
            Ty::List(elem) => format!("[{}]", elem.name()),
            Ty::Fn(params, ret) => {
                let p: Vec<String> = params.iter().map(Ty::name).collect();
                match ret.as_ref() {
                    Ty::Void => format!("fn({})", p.join(", ")),
                    r => format!("fn({}) -> {}", p.join(", "), r.name()),
                }
            }
            Ty::Task(inner) if **inner == Ty::Void => "Task".into(),
            Ty::Task(inner) => format!("Task[{}]", inner.name()),
            Ty::Fallible(inner, e) => {
                let hiba = if **e == Ty::Str { String::new() } else { e.name() };
                if **inner == Ty::Void {
                    format!("!{}", hiba)
                } else {
                    format!("{}!{}", inner.name(), hiba)
                }
            }
            Ty::Map(k, v) => format!("{{{}: {}}}", k.name(), v.name()),
            Ty::BpfKorny(k) => k.nev().into(),
            Ty::BpfUt => "bpf.Ut".into(),
            Ty::BpfGyuru(_, n) => format!("bpf.Gyuru[{}]", n),
            Ty::Csatorna(t) => format!("Csatorna[{}]", t.name()),
            Ty::Unknown => "?".into(),
        }
    }

    /// Beépített (nem rekord) típusnév feloldása.
    pub fn from_name(name: &str) -> Option<Ty> {
        Some(match name {
            "int" => Ty::Int,
            "float" => Ty::Float,
            "bool" => Ty::Bool,
            "string" => Ty::Str,
            "f32" => Ty::F32,
            _ => return FixInt::from_name(name).map(Ty::Fixed),
        })
    }

    /// A futtatókörnyezet értékfajtája (K_INT, K_FLOAT, K_BOOL, K_OBJ, K_F32, K_U64).
    pub fn fajta(&self) -> i64 {
        match self {
            Ty::Int | Ty::Mutato => 0,
            Ty::Fixed(f) if !f.signed && f.bits == 64 => 5,
            Ty::Fixed(_) => 0,
            Ty::Float => 1,
            Ty::F32 => 4,
            Ty::Bool => 2,
            _ => 3,
        }
    }

    /// Referenciaszámlált (heapen élő) típus-e.
    pub fn is_ref(&self) -> bool {
        matches!(
            self,
            Ty::Str | Ty::Atom | Ty::Record(..) | Ty::List(_) | Ty::Fn(..) | Ty::Task(_) | Ty::Fallible(..) | Ty::Map(..) | Ty::Bajtok | Ty::Enum(..) | Ty::Tuple(_) | Ty::Csatorna(_)
        )
    }
}

/// A BPF-programok környezettípusai.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum BpfKorny {
    /// XDP: a hálózati kártyáról érkező csomag (`struct xdp_md`)
    Xdp,
    /// tracepoint: a nyomkövetési pont rekordja (a mezők eltolása a tracefs `format` fájljában)
    Tracepoint,
    /// LSM-horog: a horog argumentumai (64 bites értékek / kernelobjektumok); megfigyelő mód
    Lsm,
    /// sched_ext (kísérleti): egy ütemező-visszahívás argumentumai (`struct sched_ext_ops` tagja)
    Utemezo,
}

impl BpfKorny {
    pub fn nev(self) -> &'static str {
        match self {
            BpfKorny::Xdp => "bpf.Xdp",
            BpfKorny::Tracepoint => "bpf.Tracepoint",
            BpfKorny::Lsm => "bpf.Lsm",
            BpfKorny::Utemezo => "bpf.Utemezo",
        }
    }
}

/// BPF-művelet (csak BPF-kódban): a környezet olvasása és a kernel segédfüggvényei.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum BpfOp {
    /// `Rekord.olvas(cs, eltolas)`: packed record a csomagból, határellenőrzéssel → `Rekord!`
    Olvas(RecordId),
    /// `cs.hossz()`: a csomag hossza bájtban
    Hossz,
    /// `cs.felulet()`: a fogadó hálózati felület sorszáma (ifindex)
    Felulet,
    /// `tp.u64(eltolas)` / `tp.u32(eltolas)` / `tp.i32(eltolas)`: a tracepoint-rekord egy mezője
    /// (az eltolás fordításkor ismert)
    Mezo { bajt: u32, elojeles: bool },
    /// `bpf.pid()`: a futó folyamat azonosítója (tracepointban, LSM-ben)
    Pid,
    /// `bpf.uid()`: a futó folyamat felhasználója
    Uid,
    /// `k.arg(i)`: az LSM-horog / ütemező-visszahívás i. argumentuma (64 bites érték)
    Arg(u32),
    /// `k.globalis_sorba()` / `k.helyi_sorba()` (sched_ext `enqueue`-ban): a feladat (0. argumentum)
    /// a globális vagy a helyi CPU sorába kerül, alapértelmezett időszelettel (`scx_bpf_dsq_insert`)
    ScxSorba { helyi: bool },
    /// `k.utvonal(i)`: az i. argumentum (`struct file *`) teljes útvonala (`bpf_d_path`)
    Utvonal(u32),
    /// `ut.vegzodik("…")` / `ut.kezdodik("…")` (állandó szöveggel)
    UtVegzodik,
    UtKezdodik,
    /// `bpf.ido()`: monoton idő nanoszekundumban
    Ido,
    /// `bpf.cpu()`: a processzor sorszáma
    Cpu,
    /// `bpf.veletlen()`: 32 bites véletlenszám
    Veletlen,
}

/// Modulszintű szótár, amely BPF-mapként él (a BPF-programot tartalmazó modulban).
#[derive(Debug, Clone, PartialEq)]
pub struct BpfMap {
    pub global: GlobalId,
    /// teljes név, pl. `szuro.tiltott`
    pub nev: String,
    pub kulcs: Ty,
    pub ertek: Ty,
    pub max: u32,
    /// gyűrűpuffer (`bpf.Gyuru[T]`): a T rekordja; ilyenkor a kulcs és az érték `semmi`
    pub gyuru: Option<RecordId>,
}

/// BPF-program: egy `@bpf("…")` jelölésű függvény.
#[derive(Debug, Clone, PartialEq)]
pub struct BpfProgram {
    pub func: String,
    /// a jelölés szövege: "xdp" vagy "tracepoint/<kategória>/<név>"
    pub tipus: String,
}

/// Függvényen belüli változó azonosítója (index a `TFunction::locals` vektorba).
pub type LocalId = usize;

#[derive(Debug, Clone, PartialEq)]
pub struct Local {
    pub name: String,
    pub ty: Ty,
}

/// Fordításkor ismert érték (konstansok és modulváltozók kezdőértéke).
/// A lista és a rekord statikus, „halhatatlan” objektumként kerül a programba.
#[derive(Debug, Clone, PartialEq)]
pub enum ConstVal {
    Int(i64),
    Float(f64),
    /// fix szélességű egész (a tárolt 64 bites alak)
    Fixed(i64, FixInt),
    F32(f64),
    Bool(bool),
    Str(String),
    /// atom (3.5): statikus, halhatatlan objektum, nevenként egyszer a programban
    Atom(String),
    List(Ty, Vec<ConstVal>),
    Record(Ty, Vec<ConstVal>),
    /// csak üres szótár lehet konstans (kulcs- és értéktípussal)
    EmptyMap(Ty, Ty),
    /// Nevesített függvény értékként (szimbólum, függvénytípus).
    Func(String, Ty),
}

impl ConstVal {
    pub fn ty(&self) -> Ty {
        match self {
            ConstVal::Int(_) => Ty::Int,
            ConstVal::Float(_) => Ty::Float,
            ConstVal::Fixed(_, f) => Ty::Fixed(*f),
            ConstVal::F32(_) => Ty::F32,
            ConstVal::Bool(_) => Ty::Bool,
            ConstVal::Str(_) => Ty::Str,
            ConstVal::Atom(_) => Ty::Atom,
            ConstVal::List(elem, _) => Ty::List(Box::new(elem.clone())),
            ConstVal::EmptyMap(k, v) => Ty::Map(Box::new(k.clone()), Box::new(v.clone())),
            ConstVal::Record(ty, _) | ConstVal::Func(_, ty) => ty.clone(),
        }
    }

    pub fn to_expr(&self) -> TExpr {
        let kind = match self {
            ConstVal::Int(v) => TExprKind::Int(*v),
            ConstVal::Float(v) | ConstVal::F32(v) => TExprKind::Float(*v),
            ConstVal::Fixed(v, _) => TExprKind::Int(*v),
            ConstVal::Bool(v) => TExprKind::Bool(*v),
            ConstVal::Str(v) => TExprKind::Str(v.clone()),
            ConstVal::Func(sym, _) => TExprKind::FnRef(sym.clone()),
            other => TExprKind::Static(other.clone()),
        };
        TExpr { kind, ty: self.ty() }
    }
}

/// Az összes modul együtt, egyetlen LLVM modulba fordítva.
#[derive(Debug, Clone, PartialEq)]
pub struct TProgram {
    pub records: Vec<TRecord>,
    pub globals: Vec<TGlobal>,
    pub functions: Vec<TFunction>,
    /// az extern deklarációk könyvtárai (a "C" nélkül): szerkesztéskor `-l<név>`
    pub konyvtarak: Vec<String>,
    /// BPF-mapek (index: a `bpf_map_*` hívások első argumentuma)
    pub bpf_mapok: Vec<BpfMap>,
    /// BPF-programok (index: a `bpf_betolt` első argumentuma)
    pub bpf_programok: Vec<BpfProgram>,
    /// a modulok neve és forrásfájlja (a hibakeresési információhoz)
    pub forrasok: Vec<(String, std::path::PathBuf)>,
    /// a modulok `init` blokkjainak függvényei, a betöltés (függőségi) sorrendjében: a `main`
    /// legelején futnak
    pub initek: Vec<String>,
}

#[derive(Debug, Clone, PartialEq)]
pub struct TRecord {
    /// Teljes név, pl. `geo.Pont`.
    pub symbol: String,
    pub name: String,
    pub fields: Vec<(String, Ty)>,
    /// egy felsorolt típus változata: az első (rejtett) mező a címke, a futtatókörnyezetben
    /// AUR_ENUM fajtájú (a kiírás a címkét kihagyja)
    pub valtozat: bool,
    /// `packed record`: kötött elrendezés, hálózati bájtsorrend (csak fix szélességű egész mezők)
    pub packed: bool,
}

impl TRecord {
    /// packed record mérete bájtban
    pub fn meret(&self) -> u32 {
        self.fields.iter().map(|(_, t)| match t { Ty::Fixed(f) => f.bits / 8, _ => 0 }).sum()
    }
}

/// Felsorolt típus: a változatai (név, a változat rekordja, az adatmezők típusa).
#[derive(Debug, Clone, PartialEq)]
pub struct TEnum {
    pub name: String,
    pub variants: Vec<(String, RecordId, Vec<(String, Ty)>)>,
}

/// Program szintű azonosító: index a `TProgram::globals` vektorba.
pub type GlobalId = usize;

/// Modulváltozó.
#[derive(Debug, Clone, PartialEq)]
pub struct TGlobal {
    /// Teljes név, pl. `szamlalo.szam`.
    pub symbol: String,
    pub ty: Ty,
    pub init: ConstVal,
}

#[derive(Debug, Clone, PartialEq)]
pub struct TFunction {
    /// Teljes név, pl. `matek.gyok` vagy `main.fib`.
    pub symbol: String,
    pub is_main: bool,
    pub params: Vec<LocalId>,
    pub locals: Vec<Local>,
    pub ret: Ty,
    pub body: Vec<TStmt>,
    /// `async fn`: a hívás feladatot indít (a törzs saját coroutine-veremben fut).
    pub is_async: bool,
    /// Lambdánál: az elkapott változók (helyi változóként, a closure-objektum sorrendjében).
    /// Ilyenkor a függvény első paramétere a closure-objektum (környezet).
    pub env: Option<Vec<LocalId>>,
    /// `@bpf("…")` jelölésű BPF-program (a jelölés szövege)
    pub bpf: Option<String>,
    /// csak BPF-kódban futhat (BPF-környezetet használ, közvetlenül vagy hívással): a natív
    /// kódgenerátor kihagyja
    pub csak_bpf: bool,
}

/// Változó: helyi vagy modulváltozó.
#[derive(Debug, Clone, Copy, PartialEq)]
pub enum Root {
    Local(LocalId),
    Global(GlobalId),
}

/// Írható hely: változó, és azon belül mező- / listaelem-elérések lánca.
/// Pl. `ps[2].x` → gyökér `ps`, út: `[Index(2), Field(x)]`.
#[derive(Debug, Clone, PartialEq)]
pub struct TPlace {
    pub root: Root,
    pub root_ty: Ty,
    pub path: Vec<Access>,
}

#[derive(Debug, Clone, PartialEq)]
pub enum Access {
    /// Mező sorszáma a rekordban.
    Field(usize),
    /// Index kifejezés és a forrássor (futásidejű hibaüzenethez).
    Index(TExpr, usize),
    /// Szótár kulcsa és a forrássor; íráskor hiányzó kulcs létrejön.
    MapKey(TExpr, usize),
}

#[derive(Debug, Clone, PartialEq)]
pub enum TStmt {
    /// A következő utasítások forrássora (a hibakeresési információhoz; kódot nem ad).
    Sor(usize),
    /// Deklaráció és felülírás is ide fordul: érték tárolása egy helyre.
    Store(TPlace, TExpr),
    If {
        branches: Vec<(TExpr, Vec<TStmt>)>,
        else_body: Vec<TStmt>,
    },
    While { cond: TExpr, body: Vec<TStmt> },
    /// kilépés a legbelső ciklusból
    Break,
    /// ugrás a legbelső ciklus feltételére
    Continue,
    Return(Option<TExpr>),
    Expr(TExpr),
    /// Átirányítás (`>`, `>>`, `<`, `2>`) a belső utasítás idejére: célonként (leíró,
    /// hozzáfűzés, fájlnév); a sor a megnyitás hibájához.
    Atiranyit { celok: Vec<(i64, bool, TExpr)>, body: Box<TStmt>, line: usize },
}

#[derive(Debug, Clone, PartialEq)]
pub struct TExpr {
    pub kind: TExprKind,
    pub ty: Ty,
}

#[derive(Debug, Clone, PartialEq)]
pub enum TExprKind {
    Int(i64),
    Float(f64),
    Bool(bool),
    Str(String),
    /// Konstans lista vagy rekord (statikus objektum).
    Static(ConstVal),
    Local(LocalId),
    Global(GlobalId),
    /// Az operandus típusa az operátor jelentését is meghatározza (pl. int vagy float összeadás).
    Unary(UnOp, Box<TExpr>),
    /// Az utolsó tag a forrás sora (az egész osztás futásidejű hibájához); generált kódnál 0.
    Binary(BinOp, Box<TExpr>, Box<TExpr>, usize),
    /// `func` a hívott függvény teljes neve (szimbóluma).
    Call { func: String, args: Vec<TExpr> },
    /// Típuskonverzió a kifejezés típusára: `int(x)`, `float(x)`, `string(x)`.
    Cast(Box<TExpr>),
    /// Átváltás fix szélességű számra vagy róla (`u8(x)`, `int(x)`, `f32(x)` …): ha az érték nem
    /// fér el a céltípusban, futásidejű hiba (a forrás sorával).
    Atvalt(Box<TExpr>, usize),
    /// `io.print(x)` – x tetszőleges értéktípus.
    Print(Box<TExpr>),
    /// Rekord létrehozása; a mezők a definíció sorrendjében.
    Record(RecordId, Vec<TExpr>),
    /// Listaliterál; az elemtípus a kifejezés típusából adódik.
    List(Vec<TExpr>),
    /// Szótárliterál.
    Map(Vec<(TExpr, TExpr)>),
    /// `m[k]` olvasása (hiányzó kulcs: futásidejű hiba).
    MapGet(Box<TExpr>, Box<TExpr>, usize),
    /// Mezőelérés (mező sorszáma).
    Field(Box<TExpr>, usize),
    /// Listaelem (lista, index, forrássor).
    Index(Box<TExpr>, Box<TExpr>, usize),
    /// `len(x)` listára vagy stringre.
    Len(Box<TExpr>),
    /// `xs.push(v)` – a listát helyben módosítja.
    Push(TPlace, Box<TExpr>),
    /// `xs.pop()` – az utolsó elem kivétele (forrássor a hibaüzenethez).
    Pop(TPlace, usize),
    /// Nevesített függvény értékként (szimbólum).
    FnRef(String),
    /// Lambda létrehozása: a lambda függvény szimbóluma és az elkapott értékek.
    Closure { func: String, captures: Vec<TExpr> },
    /// Függvényérték hívása.
    CallValue { callee: Box<TExpr>, args: Vec<TExpr> },
    /// `async fn` hívása: feladat indítása az argumentumokkal (az eredmény `Task[T]`).
    /// `vedett`: a `rendszer.vedett(...)` jelölése – a feladat futásidejű hibája T! hibaértékként
    /// jön vissza; az érték az eredmény becsomagolásának módja (lásd `aur_task_vedett`).
    /// `halasztott` (3.5, `async(:halasztott, f, …)`): a feladat nem indul el, az első várakozás indítja.
    Spawn { func: String, args: Vec<TExpr>, vedett: Option<i64>, halasztott: bool },
    /// Ennes létrehozása (a tagok az elemek; a típusleírót a kódgenerátor készíti).
    Tuple(Vec<TExpr>),
    /// C-függvény hívása (extern): a paraméterek típusa az argumentumoké, az eredményé a kifejezésé.
    KulsoHivas { nev: String, args: Vec<TExpr> },
    /// `await feladat`
    Await(Box<TExpr>),
    /// Beépített modul függvénye (`ido.var`, `fajl.olvas`, ...).
    Builtin(Builtin, Vec<TExpr>),
    /// A futtatókörnyezet egy csak olvasó függvényének hívása (`aur_<func>`): string-, lista-
    /// és math-függvények. Az argumentumokat kölcsönkapja; a `bits` maszkban jelölt argumentumok
    /// 64 bites mintaként (listaelemként) adódnak át.
    RtCall { func: &'static str, args: Vec<TExpr>, bits: u32 },
    /// Sikeres `T!` érték (érték nélkül a `!` sikeres értéke).
    MakeOk(Option<Box<TExpr>>),
    /// Hibaérték `hiba(üzenet)`.
    MakeErr(Box<TExpr>),
    /// `try kif`; a main-ben a hiba leállítja a programot (forrássorral).
    Try { inner: Box<TExpr>, in_main: bool, line: usize },
    /// `kif else e => kezelo`
    Else { value: Box<TExpr>, err_local: Option<LocalId>, handler: ElseHandler },
    /// Listát helyben módosító függvény (`torol`, `beszur`).
    ListMut { op: ListMut, place: TPlace, args: Vec<TExpr>, line: usize },
    /// A `bit` modul művelete: közvetlen LLVM-utasítások (GPU-kernelben is használható).
    Bit(BitOp, Vec<TExpr>),
    /// BPF-művelet (csak BPF-kódban; a natív kódgenerátor ilyet nem kap).
    Bpf(BpfOp, Vec<TExpr>),
    /// `gpu.map(xs, f)` / `gpu.reduce(xs, kezdo, f)` / `gpu.zip(xs, ys, f)`: a függvényből GPU-kernel
    /// készül. Az `init` reduce-nál a kezdőérték, zip-nél a második lista.
    /// A `site` a hibaüzenethez kell (modul indexe és pozíció).
    Gpu { op: GpuOp, list: Box<TExpr>, func: Box<TExpr>, init: Option<Box<TExpr>>, site: (usize, Pos) },
    /// Beépített listafüggvény: `each`, `map`, `filter`, `reduce` (utóbbinál kezdőértékkel), és a
    /// párhuzamos `par_*` változatok. A `site` (modul, a függvényargumentum helye) a párhuzamos
    /// ellenőrzés hibaüzenetéhez kell.
    ListOp { op: ListOp, list: Box<TExpr>, func: Box<TExpr>, init: Option<Box<TExpr>>, site: (usize, Pos) },
}

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum Builtin {
    IoSor,
    IdoVar,
    IdoUtana,
    IdoMost,
    IdoMind,
    FajlOlvas,
    FajlIr,
    FajlLetezik,
    FajlOlvasBajtok,
    FajlIrBajtok,
    IoArgumentumok,
    IoKilep,
    RendszerIndit,
    RendszerFut,
    RendszerLeallit,
    RendszerFuttat,
    RendszerKimenet,
}

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum BitOp {
    Es,
    Vagy,
    Kizaro,
    Nem,
    Balra,
    Jobbra,
    JobbraElojeles,
    ForgatBalra,
    ForgatJobbra,
    Szamol,
    Van,
    Beallit,
    Torol,
    Valt,
    Maszk,
}

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum GpuOp {
    Map,
    Reduce,
    /// `gpu.zip(xs, ys, f)`: elemenként két listán (a második lista a `Gpu` kifejezés `init` mezőjében)
    Zip,
}

#[derive(Debug, Clone, PartialEq)]
pub enum ElseHandler {
    /// tartalékérték (vagy érték nélküli kifejezés)
    Expr(Box<TExpr>),
    /// blokk; vagy return / break / continue utasítással ér véget, vagy az utolsó sora
    /// (a második mező) adja a tartalékértéket
    Block(Vec<TStmt>, Option<Box<TExpr>>),
}

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum ListMut {
    Torol,
    Beszur,
    /// szótár kulcsának törlése
    MapTorol,
    /// bájtsor: `b[i] = x`, `b.push(x)`, `b.pop()`, `b.hozzafuz(c)`
    BajtIr,
    BajtPush,
    BajtPop,
    BajtHozzafuz,
}

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum ListOp {
    Each,
    Map,
    Filter,
    Reduce,
    /// párhuzamos változatok (3.6): a lista szeletei több szálon; a függvény lambda vagy
    /// nevesített függvény, amelyet a képesség-ellenőrző `Cel::Parhuzamos`-ra igazol
    ParMap,
    ParFilter,
    /// `par_reduce(init, f)`: f: fn(E, E) -> E, asszociatív kell legyen (a szeletek
    /// részeredményei f-fel fűződnek össze, init-tel kezdve)
    ParReduce,
}

impl ListOp {
    pub fn parhuzamos(self) -> bool {
        matches!(self, ListOp::ParMap | ListOp::ParFilter | ListOp::ParReduce)
    }
}
