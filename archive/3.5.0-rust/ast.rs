use crate::error::Pos;

/// Egy forrásfájl = egy modul.
#[derive(Debug, Clone, PartialEq)]
pub struct Module {
    /// Az opcionális `module név` sor.
    pub decl: Option<(String, Pos)>,
    /// `unsafe module név`: itt állhat `extern` deklaráció és nyers mutató (`mutato`, `memoria`).
    pub unsafe_: bool,
    pub uses: Vec<Use>,
    pub items: Vec<Item>,
}

/// `use a.b [as x] [(nev1, nev2)]`
#[derive(Debug, Clone, PartialEq)]
pub struct Use {
    pub path: Vec<String>,
    pub alias: Option<String>,
    pub names: Vec<(String, Pos)>,
    pub pos: Pos,
}

impl Use {
    /// A név, amellyel a modulra a fájlban hivatkozni lehet.
    pub fn local_name(&self) -> &str {
        self.alias.as_deref().unwrap_or_else(|| self.path.last().unwrap())
    }
}

/// Modulszintű elem.
#[derive(Debug, Clone, PartialEq)]
pub enum Item {
    Function(Function),
    /// `[pub] const NEV [: típus] = kif`
    Const(Binding),
    /// `nev := kif` vagy `nev: típus = kif` – mindig privát modulváltozó.
    Global(Binding),
    /// `[pub] record Nev` + behúzott mezőlista
    Record(Record),
    /// `extern "könyvtár" fn név(paraméterek) [-> típus]` – C-függvény (csak unsafe module-ban).
    Extern(Extern),
    /// `[pub] enum Nev` + behúzott változatlista
    Enum(EnumDef),
    /// `test "név"` + behúzott blokk; csak az `aurela teszt` fordítja le.
    Test(Test),
    /// `init` + behúzott blokk: a modul inicializálása (a `main` előtt, a betöltés sorrendjében).
    /// A `Test` szerkezetét használja (üres névvel).
    Init(Test),
}

/// Felsorolt típus: változatok, mindegyiknek lehet adatmezője (`Naploz(ok: int)`).
#[derive(Debug, Clone, PartialEq)]
pub struct EnumDef {
    pub name: String,
    pub variants: Vec<Variant>,
    pub public: bool,
    pub pos: Pos,
}

#[derive(Debug, Clone, PartialEq)]
pub struct Variant {
    pub name: String,
    /// a mezők; névtelen mezőnél (`Hiba(string)`) a név a sorszám ("0", "1" …)
    pub fields: Vec<Field>,
    pub pos: Pos,
}

/// Minta a match ágában.
#[derive(Debug, Clone, PartialEq)]
pub enum PatternKind {
    /// `_`
    Wild,
    /// szám, szöveg vagy logikai literál
    Lit(Expr),
    /// `Valtozat`, `Valtozat(a, _)`, `Enum.Valtozat(a)`; a kötött nevek (`_`: nincs kötés)
    Variant { path: Vec<String>, binds: Vec<(String, Pos)> },
    /// `(:ok, v)` – ennes-minta (3.5): elemenként minta
    Tuple(Vec<Pattern>),
    /// puszta név ennes-mintában: felsorolt változat, ha az elem típusában van ilyen, különben kötés
    Name(String),
}

/// A match egy ága: minták (`|`-vel), őrfeltétel (`when`), törzs.
#[derive(Debug, Clone, PartialEq)]
pub struct MatchArm {
    pub patterns: Vec<Pattern>,
    pub guard: Option<Expr>,
    pub body: Vec<Stmt>,
}

#[derive(Debug, Clone, PartialEq)]
pub struct Pattern {
    pub kind: PatternKind,
    pub pos: Pos,
}

/// Külső (C) függvény deklarációja. A `konyvtar` "C", ha a libc-ben van; különben a
/// szerkesztéskor `-l<konyvtar>`-ral kapcsolódik (pl. "z" a libz).
#[derive(Debug, Clone, PartialEq)]
pub struct Extern {
    pub name: String,
    pub konyvtar: String,
    pub params: Vec<Param>,
    pub ret: Option<TypeExpr>,
    pub pos: Pos,
}

/// Tesztblokk: a törzse `-> !` függvényként fut, `await` és `try` használható benne.
#[derive(Debug, Clone, PartialEq)]
pub struct Test {
    pub name: String,
    pub body: Vec<Stmt>,
    pub pos: Pos,
}

#[derive(Debug, Clone, PartialEq)]
pub struct Binding {
    pub name: String,
    pub ty: Option<TypeExpr>,
    pub value: Expr,
    pub public: bool,
    pub pos: Pos,
}

#[derive(Debug, Clone, PartialEq)]
pub struct Record {
    pub name: String,
    pub fields: Vec<Field>,
    pub public: bool,
    /// `packed record`: kötött elrendezés (a mezők sorrendje és mérete rögzített, hálózati
    /// bájtsorrend); csak fix szélességű egész mezői lehetnek
    pub packed: bool,
    /// generikus rekord típusparaméterei: `record Par[A, B]`
    pub tipus_parameterek: Vec<String>,
    /// a típusparaméterek megkötései (párhuzamos a fentivel): `record Doboz[T: Szam]`
    pub megkotesek: Vec<Option<(String, Pos)>>,
    pub pos: Pos,
}

/// A beépített megkötések és a leírásuk (a hibaüzenethez).
pub const MEGKOTESEK: &[(&str, &str)] = &[
    ("Szam", "szám: int, float, f32 vagy fix szélességű egész"),
    ("Rendezheto", "rendezhető: szám, string vagy atom"),
    ("Kulcs", "szótárkulcs: egész szám, string, bool vagy atom"),
];

#[derive(Debug, Clone, PartialEq)]
pub struct Field {
    pub name: String,
    pub ty: TypeExpr,
    pub pos: Pos,
}

#[derive(Debug, Clone, PartialEq)]
pub struct Function {
    pub name: String,
    pub params: Vec<Param>,
    pub ret: Option<TypeExpr>,
    pub body: Vec<Stmt>,
    pub public: bool,
    /// `async fn`: a hívás háttérben futó feladatot (`Task[T]`) ad vissza.
    pub is_async: bool,
    /// `@bpf("xdp")`: BPF-program (a kernelben fut); a szöveg a programtípus / horog
    pub bpf: Option<(String, Pos)>,
    /// generikus függvény típusparaméterei: `fn elso[T](xs: [T]) -> T`
    pub tipus_parameterek: Vec<String>,
    /// a típusparaméterek megkötései (párhuzamos a fentivel): `fn max[T: Rendezheto]`
    pub megkotesek: Vec<Option<(String, Pos)>>,
    pub pos: Pos,
}

#[derive(Debug, Clone, PartialEq)]
pub struct Param {
    pub name: String,
    pub ty: TypeExpr,
    pub pos: Pos,
}

/// Típus a forrásban: `int`, `Pont`, `geo.Pont`, `[int]`, `[[Pont]]`.
#[derive(Debug, Clone, PartialEq)]
pub struct TypeExpr {
    pub kind: TypeExprKind,
    pub pos: Pos,
}

#[derive(Debug, Clone, PartialEq)]
pub enum TypeExprKind {
    Named(Vec<String>),
    /// Paraméterezett típus: `Task[int]`.
    Applied(Vec<String>, Vec<TypeExpr>),
    List(Box<TypeExpr>),
    /// `fn(int, string) -> bool`; visszatérési típus nélkül `fn(string)`.
    Fn(Vec<TypeExpr>, Option<Box<TypeExpr>>),
    /// `T!` – érték vagy hiba; `!` egymagában: csak hiba lehet, érték nincs. A második a hiba
    /// típusa (`T!Hiba`), ha nem a szöveges alapértelmezés.
    Fallible(Option<Box<TypeExpr>>, Option<Box<TypeExpr>>),
    /// `{K: V}` szótár
    Map(Box<TypeExpr>, Box<TypeExpr>),
    /// `(T, U, …)` ennes (többértékű visszatéréshez)
    Tuple(Vec<TypeExpr>),
}

#[derive(Debug, Clone, PartialEq)]
pub struct Stmt {
    pub kind: StmtKind,
    pub pos: Pos,
}

#[derive(Debug, Clone, PartialEq)]
pub enum StmtKind {
    /// `x := kif` vagy `x: típus = kif` – új változó deklarálása.
    Let {
        name: String,
        ty: Option<TypeExpr>,
        value: Expr,
    },
    /// `cel = kif`, ahol a cél változó, mező (`p.x`) vagy listaelem (`xs[i]`).
    Assign { target: Expr, value: Expr },
    /// `if` + tetszőleges számú `elif`, opcionális `else`.
    If {
        branches: Vec<(Expr, Vec<Stmt>)>,
        else_body: Option<Vec<Stmt>>,
    },
    While { cond: Expr, body: Vec<Stmt> },
    /// `for x in xs`, `for i, x in xs`, `for i in a..b`
    For {
        vars: Vec<(String, Pos)>,
        iter: Expr,
        range_end: Option<Expr>,
        body: Vec<Stmt>,
    },
    Break,
    Continue,
    Return(Option<Expr>),
    /// `(a, b) := kif` – ennes szétbontása új változókba (`_`: eldobva)
    LetTuple { names: Vec<(String, Pos)>, value: Expr },
    /// `match kif` + ágak: minták (`|`-vel több is), őrfeltétel (`when`) és törzs
    Match { value: Expr, arms: Vec<MatchArm> },
    Expr(Expr),
    /// `kif > "fájl"`, `kif >> "fájl"`, `kif < "fájl"`, `kif 2> "fájl"` – a bash átirányításai:
    /// a kifejezés-utasítás idejére a standard kimenet / bemenet / hibakimenet a fájl
    Atiranyit { expr: Expr, celok: Vec<Atiranyitas> },
}

/// Egy átirányítás: melyik leíró (0: bemenet, 1: kimenet, 2: hibakimenet), hozzáfűzés-e (`>>`),
/// és a cél (string kifejezés).
#[derive(Debug, Clone, PartialEq)]
pub struct Atiranyitas {
    pub fd: i64,
    pub hozzafuz: bool,
    pub cel: Expr,
    pub pos: Pos,
}

#[derive(Debug, Clone, PartialEq)]
pub struct Expr {
    pub kind: ExprKind,
    pub pos: Pos,
}

#[derive(Debug, Clone, PartialEq)]
pub enum ExprKind {
    Int(i64),
    Float(f64),
    Bool(bool),
    Str(String),
    /// Egyszerű név: változó, konstans, függvény, rekord vagy modul.
    Name(String),
    /// `kif.nev` – mezőelérés, minősített név (`matek.PI`) vagy pont-szintaxisú hívás része.
    Field(Box<Expr>, String),
    /// `kif[index]`
    Index(Box<Expr>, Box<Expr>),
    /// `[a, b, c]`
    List(Vec<Expr>),
    /// `(a, b)` ennes
    Tuple(Vec<Expr>),
    /// `{k: v, ...}`
    Map(Vec<(Expr, Expr)>),
    Unary(UnOp, Box<Expr>),
    /// `await feladat`
    Await(Box<Expr>),
    /// `try kif` – hiba esetén a hibát továbbadja a hívónak.
    Try(Box<Expr>),
    /// `kif else e => tartalek` – a hiba helyben kezelése.
    Else { value: Box<Expr>, err: Option<(String, Pos)>, handler: LambdaBody },
    Binary(BinOp, Box<Expr>, Box<Expr>),
    /// `hivott(arg, nev: arg)` – függvényhívás, rekord létrehozása vagy pont-szintaxisú hívás.
    Call { callee: Box<Expr>, args: Vec<Arg> },
    /// Névtelen függvény: `x => x * 2`, `(a: int, b: int) => a + b`, vagy blokktörzzsel.
    /// `is_async`: `async x => …` – a hívás feladatot indít (Task[T]), a törzsben await állhat
    Lambda { params: Vec<LambdaParam>, body: LambdaBody, is_async: bool },
    /// `:nev` – atom (3.5)
    Atom(String),
    /// `async(f, a, b)` / `async(:halasztott, f, a)` – C++-szerű indítás (3.5): bármely
    /// függvény feladatként; a `halasztott` az első várakozásig nem indul el
    AsyncInditas { halasztott: bool, func: Box<Expr>, args: Vec<Expr> },
}

#[derive(Debug, Clone, PartialEq)]
pub struct LambdaParam {
    pub name: String,
    pub ty: Option<TypeExpr>,
    pub pos: Pos,
}

#[derive(Debug, Clone, PartialEq)]
pub enum LambdaBody {
    /// `=> kifejezés` – az értéke a visszatérési érték.
    Expr(Box<Expr>),
    /// `=>` sorvége + behúzott blokk.
    Block(Vec<Stmt>),
}

#[derive(Debug, Clone, PartialEq)]
pub struct Arg {
    /// Név szerinti argumentum (`x: 1.0`), rekord létrehozásához.
    pub name: Option<(String, Pos)>,
    pub value: Expr,
}

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum UnOp {
    Neg,
    Not,
}

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum BinOp {
    Add,
    Sub,
    Mul,
    /// körbeforduló (túlcsordulás-ellenőrzés nélküli) `+%`, `-%`, `*%`
    WrapAdd,
    WrapSub,
    WrapMul,
    Div,
    Mod,
    Eq,
    Ne,
    Lt,
    Le,
    Gt,
    Ge,
    And,
    Or,
}
