//! Típusellenőrzés és névfeloldás: modulok AST-je → egyetlen típusos program.
//!
//! Szabályok röviden:
//! - változó `:=`-vel vagy `név: típus = érték` formában deklarálható, `=`-vel felülírható
//! - a változók blokkszintűek; egy látható nevet nem lehet újra deklarálni (nincs árnyékolás)
//! - szigorú típusok: nincs automatikus int ↔ float átváltás, a feltétel csak `bool` lehet
//! - modulok: `pub fn` / `pub const` / `pub record` látszik kívülről; a modulváltozó mindig privát
//! - konstansok és modulváltozók kezdőértéke fordításkor kiszámolható kifejezés
//! - pont-szintaxis: `x.f(a)` = `f(x, a)`; `f` a látható függvények, majd `x` rekordtípusának
//!   modulja (`pub` függvények) között keresendő

use std::cell::RefCell;
use std::collections::{HashMap, HashSet};
use std::rc::Rc;

use crate::ast::*;
use crate::kepesseg::{self, Cel, FnKep, Kepesseg};
use crate::error::{CompileError, Pos, Result};
use crate::loader::{SourceModule, BUILTIN_MODULES, ENTRY_MODULE};
use crate::tast::*;

/// Hiba és a modul indexe, amelyben keletkezett (a fájlnévhez a hibaüzenetben).
#[derive(Debug)]
pub struct ModuleError {
    pub module: usize,
    pub err: CompileError,
}

/// A modulok függőségi sorrendben érkeznek (a belépő modul az utolsó).
pub fn check(modules: &[SourceModule]) -> std::result::Result<TProgram, ModuleError> {
    check_cel(modules, true)
}

/// `kell_main`: a belépő modulnak kell-e main függvény (a `--cel bpf` fordításnál nem kell).
pub fn check_cel(modules: &[SourceModule], kell_main: bool) -> std::result::Result<TProgram, ModuleError> {
    let mut checker = Checker {
        kell_main,
        initek: Vec::new(),
        modules,
        infos: Vec::new(),
        index: modules.iter().enumerate().map(|(i, m)| (m.name.clone(), i)).collect(),
        records: RefCell::new(Vec::new()),
        record_module: RefCell::new(Vec::new()),
        importok: Vec::new(),
        gen_fns: Vec::new(),
        gen_records: Vec::new(),
        fn_peldanyok: RefCell::new(HashMap::new()),
        rekord_peldanyok: RefCell::new(HashMap::new()),
        peldany_rekord_info: RefCell::new(HashMap::new()),
        peldany_fuggvenyek: RefCell::new(Vec::new()),
        globals: Vec::new(),
        functions: Vec::new(),
        konyvtarak: std::collections::BTreeSet::new(),
        enums: Vec::new(),
        enum_module: Vec::new(),
        kepessegek: RefCell::new(HashMap::new()),
        bpf_mapok: Vec::new(),
        bpf_map_of: HashMap::new(),
        bpf_programok: Vec::new(),
    };
    for i in 0..modules.len() {
        checker.module(i).map_err(|err| ModuleError { module: err.modul.unwrap_or(i), err })?;
    }
    let tabla = checker.kepessegek.into_inner();
    let mut functions = checker.functions;
    functions.extend(checker.peldany_fuggvenyek.into_inner());
    let mut program = TProgram {
        records: checker.records.into_inner(),
        globals: checker.globals,
        functions,
        konyvtarak: checker.konyvtarak.into_iter().collect(),
        bpf_mapok: checker.bpf_mapok,
        bpf_programok: checker.bpf_programok,
        forrasok: modules.iter().map(|m| (m.name.clone(), m.file.clone())).collect(),
        initek: checker.initek,
    };
    // a GPU-ra és a kernelbe (BPF) szánt függvények ellenőrzése a képességeik alapján
    crate::gpu::validate(&program, &tabla).map_err(|(module, err)| ModuleError { module, err })?;
    crate::parhuzamos::validate(&program, &tabla).map_err(|(module, err)| ModuleError { module, err })?;
    bpf_ellenoriz(&mut program, &tabla)?;
    Ok(program)
}

/// A BPF-programok képesség-ellenőrzése; a csak BPF-ben futtatható függvények megjelölése, és
/// annak ellenőrzése, hogy natív kód ne hívja őket.
fn bpf_ellenoriz(program: &mut TProgram, tabla: &HashMap<String, FnKep>) -> std::result::Result<(), ModuleError> {
    for bp in &program.bpf_programok {
        let cel = Cel::Bpf { nyomkoveto: bp.tipus.starts_with("tracepoint/") || bp.tipus.starts_with("lsm/") };
        kepesseg::ellenoriz(tabla, &bp.func, cel).map_err(|s| ModuleError {
            module: s.modul,
            err: CompileError::new(
                s.pos,
                format!(
                    "a(z) '{}' BPF-programban nem használható: {}{}",
                    kepesseg::rovid(&bp.func),
                    s.ok,
                    s.lanc_szoveg()
                ),
            ),
        })?;
    }
    let csak = kepesseg::csak_bpf(tabla);
    // a BPF-programokból elérhető függvények
    let mut elerheto: HashSet<String> = HashSet::new();
    let mut munka: Vec<String> = program.bpf_programok.iter().map(|p| p.func.clone()).collect();
    while let Some(sym) = munka.pop() {
        if !elerheto.insert(sym.clone()) {
            continue;
        }
        if let Some(k) = tabla.get(&sym) {
            munka.extend(k.hivasok.iter().map(|(h, _)| h.clone()));
        }
    }
    for f in &program.functions {
        let Some(kep) = tabla.get(&f.symbol) else { continue };
        let kozvetlen = kep.elemek.iter().any(|(k, _)| *k == Kepesseg::BpfKorny);
        // a hívással „csak BPF” függvény natív kód, ha egyetlen BPF-program sem éri el
        if csak.contains(&f.symbol) && (kozvetlen || elerheto.contains(&f.symbol)) {
            continue;
        }
        if let Some((h, pos)) = kep.hivasok.iter().find(|(h, _)| csak.contains(h)) {
            return Err(ModuleError {
                module: kep.modul,
                err: CompileError::new(
                    *pos,
                    format!(
                        "a(z) '{}' csak BPF-programban futhat (BPF-környezetet használ), natív kódból nem hívható",
                        kepesseg::rovid(h)
                    ),
                ),
            });
        }
    }
    for f in &mut program.functions {
        f.csak_bpf = csak.contains(&f.symbol);
    }
    Ok(())
}

/// Egy BPF-map alapértelmezett mérete (elemszám).
const BPF_MAP_MERET: u32 = 10240;

// ---- modulszintű nyilvántartás ----

struct FnInfo {
    symbol: String,
    params: Vec<Ty>,
    ret: Ty,
    public: bool,
    is_entry_main: bool,
    is_async: bool,
    /// extern (C) függvény: a könyvtára ("C" a libc); a `symbol` ilyenkor a C-név
    kulso: Option<String>,
    /// `@bpf("…")` jelölésű BPF-program: a jelölés szövege
    bpf: Option<String>,
}

enum Symbol {
    Function(FnInfo),
    Const { value: ConstVal, public: bool },
    Global { id: GlobalId, ty: Ty },
    Record { id: RecordId, public: bool },
    Enum { id: usize, public: bool },
    /// generikus függvény (index a `gen_fns`-be); hívásnál példányosul
    GenFn { idx: usize, public: bool },
    /// generikus rekord (index a `gen_records`-ba); típusként (`Par[int, string]`) példányosul
    GenRecord { idx: usize, public: bool },
}

impl Symbol {
    fn is_public(&self) -> bool {
        match self {
            Symbol::Function(f) => f.public,
            Symbol::Const { public, .. } | Symbol::Record { public, .. } | Symbol::Enum { public, .. } => *public,
            Symbol::GenFn { public, .. } | Symbol::GenRecord { public, .. } => *public,
            Symbol::Global { .. } => false,
        }
    }
}

struct ModuleInfo {
    name: String,
    symbols: HashMap<String, Symbol>,
}

/// Mire hivatkozik egy importált modulnév.
#[derive(Clone, Copy, PartialEq)]
enum Target {
    /// beépített modul (`io`, `ido`, `fajl`)
    Builtin(&'static str),
    Module(usize),
}

/// A beépített modulok függvényei.
/// Rendszerfüggvények táblázata: (modul, név) → (futtatókörnyezeti függvény, paraméterek, eredmény).
/// A hívás `RtCall`-ként fordul (`@aur_<függvény>`, kölcsönkapott argumentumokkal), így egy új
/// függvényhez csak egy sor kell ide és a C-oldali megvalósítás (`runtime/io.c`).
fn rendszer_fn(module: &str, name: &str) -> Option<(&'static str, Vec<Ty>, Ty)> {
    let s = || Ty::Str;
    let hiba = |t: Ty| Ty::hibas(t);
    let semmi = || Ty::hibas(Ty::Void);
    Some(match (module, name) {
        // terminál: munkakezelés, nyers mód, billentyűnkénti olvasás (sorszerkesztőhöz)
        ("terminal", "e") => ("terminal_e", vec![], Ty::Bool),
        ("terminal", "atvesz") => ("terminal_atvesz", vec![], semmi()),
        ("terminal", "visszaad") => ("terminal_visszaad", vec![], Ty::Void),
        ("terminal", "nyers") => ("terminal_nyers", vec![Ty::Bool], semmi()),
        ("terminal", "billentyu") => ("terminal_billentyu", vec![], Ty::Task(Box::new(s()))),
        ("terminal", "oszlopok") => ("terminal_oszlopok", vec![], Ty::Int),
        ("terminal", "sorok") => ("terminal_sorok", vec![], Ty::Int),
        ("terminal", "tty_bemenet") => ("terminal_tty_bemenet", vec![], semmi()),
        // pszeudoterminál: egy program saját terminálon (a gorgeto és hasonló terminálprogramokhoz)
        ("terminal", "pty_indit") => ("terminal_pty_indit", vec![s(), Ty::List(Box::new(s()))], hiba(Ty::Int)),
        ("terminal", "pty_pid") => ("terminal_pty_pid", vec![Ty::Int], Ty::Int),
        ("terminal", "pty_olvas") => ("terminal_pty_olvas", vec![Ty::Int, Ty::Int], hiba(Ty::Bajtok)),
        ("terminal", "pty_ir") => ("terminal_pty_ir", vec![Ty::Int, Ty::Bajtok], semmi()),
        ("terminal", "pty_meret") => ("terminal_pty_meret", vec![Ty::Int, Ty::Int, Ty::Int], Ty::Void),
        // csővezetékek és munkák (folyamatcsoportok)
        ("rendszer", "csovezetek") => {
            let parancsok = || Ty::List(Box::new(Ty::List(Box::new(s()))));
            ("rendszer_csovezetek", vec![parancsok(), parancsok(), Ty::Bool], hiba(Ty::List(Box::new(Ty::Int))))
        }
        ("rendszer", "munka_folytat") => {
            ("rendszer_munka_folytat", vec![Ty::Int, Ty::Bool], hiba(Ty::List(Box::new(Ty::Int))))
        }
        ("rendszer", "munka_allapot") => ("rendszer_munka_allapot", vec![Ty::Int], Ty::List(Box::new(Ty::Int))),
        ("rendszer", "szulo") => ("rendszer_szulo", vec![], Ty::Int),
        // jelzések
        ("rendszer", "jelzes") => ("rendszer_jelzes", vec![Ty::List(Box::new(Ty::Int))], Ty::Task(Box::new(Ty::Int))),
        ("rendszer", "jelzes_kuld") => ("rendszer_jelzes_kuld", vec![Ty::Int, Ty::Int], semmi()),
        ("rendszer", "jelzes_csoportnak") => ("rendszer_jelzes_csoportnak", vec![Ty::Int, Ty::Int], semmi()),
        ("rendszer", "jelzes_mindenkinek") => ("rendszer_jelzes_mindenkinek", vec![Ty::Int], semmi()),
        ("rendszer", "jelzes_figyelmen_kivul") => ("rendszer_jelzes_figyelmen_kivul", vec![Ty::Int], semmi()),
        ("rendszer", "jelzes_alap") => ("rendszer_jelzes_alap", vec![Ty::Int], semmi()),
        ("rendszer", "jelzes_neve") => ("rendszer_jelzes_neve", vec![Ty::Int], s()),
        ("rendszer", "ctrl_alt_del_jelzes") => ("rendszer_ctrl_alt_del_jelzes", vec![], semmi()),
        ("rendszer", "kornyezet_nevek") => ("rendszer_kornyezet_nevek", vec![], Ty::List(Box::new(s()))),
        ("rendszer", "kornyezet_torol") => ("rendszer_kornyezet_torol", vec![s()], semmi()),
        ("fajl", "futtathato") => ("fajl_futtathato", vec![s()], Ty::Bool),
        // fájlinformáció és -tulajdonságok (az alapeszközökhöz)
        ("fajl", "info") => ("fajl_info", vec![s()], hiba(Ty::List(Box::new(Ty::Int)))),
        ("fajl", "hivatkozas_celja") => ("fajl_hivatkozas_celja", vec![s()], hiba(s())),
        ("fajl", "idobelyeg") => ("fajl_idobelyeg", vec![s(), Ty::Int], semmi()),
        ("fajl", "tulajdonos") => ("fajl_tulajdonos", vec![s(), Ty::Int, Ty::Int], semmi()),
        ("rendszer", "fajlrendszer") => ("rendszer_fajlrendszer", vec![s()], hiba(Ty::List(Box::new(Ty::Int)))),
        ("ido", "unix") => ("rendszer_ido_unix", vec![], Ty::Int),
        ("ido", "mikro") => ("rendszer_ido_mikro", vec![], Ty::Int),
        ("rendszer", "gyerek_cpu") => ("rendszer_gyerek_cpu", vec![], Ty::List(Box::new(Ty::Int))),
        ("io", "program_neve") => ("io_program_neve", vec![], s()),
        // nyers memória (csak unsafe module-ban: a `use memoria` ott engedélyezett)
        ("memoria", "foglal") => ("memoria_foglal", vec![Ty::Int], Ty::Mutato),
        ("memoria", "felszabadit") => ("memoria_felszabadit", vec![Ty::Mutato], Ty::Void),
        ("memoria", "null") => ("memoria_null", vec![], Ty::Mutato),
        ("memoria", "eltol") => ("memoria_eltol", vec![Ty::Mutato, Ty::Int], Ty::Mutato),
        ("memoria", "olvas_bajtok") => ("memoria_olvas_bajtok", vec![Ty::Mutato, Ty::Int], Ty::Bajtok),
        ("memoria", "ir_bajtok") => ("memoria_ir_bajtok", vec![Ty::Mutato, Ty::Bajtok], Ty::Void),
        ("memoria", "szoveg") => ("memoria_szoveg", vec![Ty::Mutato], s()),
        ("memoria", "szovegbol") => ("memoria_szovegbol", vec![s()], Ty::Mutato),
        ("memoria", "olvas_u8") => ("memoria_olvas_u8", vec![Ty::Mutato], Ty::Fixed(FixInt { bits: 8, signed: false })),
        ("memoria", "olvas_i32") => ("memoria_olvas_i32", vec![Ty::Mutato], Ty::Fixed(FixInt { bits: 32, signed: true })),
        ("memoria", "olvas_u32") => ("memoria_olvas_u32", vec![Ty::Mutato], Ty::Fixed(FixInt { bits: 32, signed: false })),
        ("memoria", "olvas_u64") => ("memoria_olvas_u64", vec![Ty::Mutato], Ty::Fixed(FixInt { bits: 64, signed: false })),
        ("memoria", "olvas_int") => ("memoria_olvas_int", vec![Ty::Mutato], Ty::Int),
        ("memoria", "olvas_mutato") => ("memoria_olvas_mutato", vec![Ty::Mutato], Ty::Mutato),
        ("memoria", "ir_u8") => ("memoria_ir_u8", vec![Ty::Mutato, Ty::Fixed(FixInt { bits: 8, signed: false })], Ty::Void),
        ("memoria", "ir_i32") => ("memoria_ir_i32", vec![Ty::Mutato, Ty::Fixed(FixInt { bits: 32, signed: true })], Ty::Void),
        ("memoria", "ir_u32") => ("memoria_ir_u32", vec![Ty::Mutato, Ty::Fixed(FixInt { bits: 32, signed: false })], Ty::Void),
        ("memoria", "ir_u64") => ("memoria_ir_u64", vec![Ty::Mutato, Ty::Fixed(FixInt { bits: 64, signed: false })], Ty::Void),
        ("memoria", "ir_int") => ("memoria_ir_int", vec![Ty::Mutato, Ty::Int], Ty::Void),
        ("memoria", "ir_mutato") => ("memoria_ir_mutato", vec![Ty::Mutato, Ty::Mutato], Ty::Void),
        // nyers (bájtsoros) be- és kimenet
        ("fajl", "olvas_nyers") => ("fajl_olvas_nyers", vec![s()], Ty::Task(Box::new(hiba(Ty::Bajtok)))),
        ("fajl", "ir_nyers") => ("fajl_ir_nyers", vec![s(), Ty::Bajtok], Ty::Task(Box::new(semmi()))),
        ("io", "olvas_nyers") => ("io_olvas_nyers", vec![], Ty::Task(Box::new(Ty::Bajtok))),
        ("io", "ir_nyers") => ("io_ir_nyers", vec![Ty::Bajtok], Ty::Void),
        // kiírás sortörés nélkül (prompt, folyamatjelző); a kimenet azonnal megjelenik
        ("io", "kiir") => ("io_kiir", vec![s()], Ty::Void),
        // egy sor a szabványos hibakimenetre (a héj és az eszközök hibaüzenetei)
        ("io", "hibat_ir") => ("io_hibat_ir", vec![s()], Ty::Void),
        // fájlrendszer és csatolás
        ("rendszer", "csatol") => ("rendszer_csatol", vec![s(), s(), s(), s()], semmi()),
        ("rendszer", "lecsatol") => ("rendszer_lecsatol", vec![s()], semmi()),
        // a gép leállítása (csak PID 1-ként, vagy CAP_SYS_BOOT joggal)
        ("rendszer", "kikapcsol") => ("rendszer_kikapcsol", vec![], semmi()),
        ("rendszer", "ujraindit") => ("rendszer_ujraindit", vec![], semmi()),
        // folyamatok
        ("rendszer", "begyujt") => ("rendszer_begyujt", vec![], Ty::List(Box::new(Ty::Int))),
        ("rendszer", "pid") => ("rendszer_pid", vec![], Ty::Int),
        ("rendszer", "felhasznalo") => ("rendszer_felhasznalo", vec![], Ty::Int),
        // környezet
        ("rendszer", "kornyezet") => ("rendszer_kornyezet", vec![s()], s()),
        ("rendszer", "kornyezet_beallit") => ("rendszer_kornyezet_beallit", vec![s(), s()], semmi()),
        ("rendszer", "gepnev") => ("rendszer_gepnev", vec![], s()),
        ("rendszer", "gepnev_beallit") => ("rendszer_gepnev_beallit", vec![s()], semmi()),
        ("rendszer", "munkakonyvtar") => ("rendszer_munkakonyvtar", vec![], s()),
        ("rendszer", "konyvtarba") => ("rendszer_konyvtarba", vec![s()], semmi()),
        // könyvtárak és fájlok
        ("fajl", "lista") => ("fajl_lista", vec![s()], hiba(Ty::List(Box::new(Ty::Str)))),
        ("fajl", "konyvtar_e") => ("fajl_konyvtar_e", vec![s()], Ty::Bool),
        ("fajl", "uj_konyvtar") => ("fajl_uj_konyvtar", vec![s()], semmi()),
        ("fajl", "torol") => ("fajl_torol", vec![s()], semmi()),
        ("fajl", "atnevez") => ("fajl_atnevez", vec![s(), s()], semmi()),
        ("fajl", "jogok") => ("fajl_jogok", vec![s(), Ty::Int], semmi()),
        ("fajl", "hivatkozas") => ("fajl_hivatkozas", vec![s(), s()], semmi()),
        ("rendszer", "modul_betolt") => ("rendszer_modul_betolt", vec![s(), s()], semmi()),
        ("rendszer", "veletlen_bajtok") => ("rendszer_veletlen_bajtok", vec![Ty::Int], Ty::Bajtok),
        ("rendszer", "var_ra") => ("rendszer_var_ra", vec![Ty::Int], Ty::Int),
        // nyers blokkeszköz- és képfájl-elérés (a telepítőhöz és a lemezkép-készítőhöz)
        ("fajl", "meret") => ("fajl_meret", vec![s()], hiba(Ty::Int)),
        ("fajl", "ir_helyre") => ("fajl_ir_helyre", vec![s(), Ty::Int, Ty::Bajtok], semmi()),
        ("fajl", "olvas_helyrol") => ("fajl_olvas_helyrol", vec![s(), Ty::Int, Ty::Int], hiba(Ty::Bajtok)),
        ("fajl", "letrehoz_meret") => ("fajl_letrehoz_meret", vec![s(), Ty::Int], semmi()),
        ("rendszer", "indit_kimenettel") => ("rendszer_indit_kimenettel", vec![s(), Ty::List(Box::new(s())), s()], hiba(Ty::Int)),
        // hálózat (runtime/halo.c): IPv4, egész számú socketleírók
        ("halo", "feloldas") => ("halo_feloldas", vec![s()], hiba(s())),
        ("halo", "tcp_kapcsolodik") => ("halo_tcp_kapcsolodik", vec![s(), Ty::Int], hiba(Ty::Int)),
        ("halo", "tcp_figyel") => ("halo_tcp_figyel", vec![s(), Ty::Int], hiba(Ty::Int)),
        ("halo", "elfogad") => ("halo_elfogad", vec![Ty::Int], hiba(Ty::Int)),
        ("halo", "kuld") => ("halo_kuld", vec![Ty::Int, Ty::Bajtok], semmi()),
        ("halo", "fogad") => ("halo_fogad", vec![Ty::Int, Ty::Int], hiba(Ty::Bajtok)),
        ("halo", "bezar") => ("halo_bezar", vec![Ty::Int], Ty::Void),
        ("halo", "idokorlat") => ("halo_idokorlat", vec![Ty::Int, Ty::Int], semmi()),
        ("halo", "udp_nyit") => ("halo_udp_nyit", vec![s(), Ty::Int], hiba(Ty::Int)),
        ("halo", "udp_kuld") => ("halo_udp_kuld", vec![Ty::Int, s(), Ty::Int, Ty::Bajtok], semmi()),
        ("halo", "udp_fogad") => ("halo_udp_fogad", vec![Ty::Int, Ty::Int], hiba(Ty::Bajtok)),
        ("halo", "felado") => ("halo_felado", vec![Ty::Int], s()),
        ("halo", "icmp_nyit") => ("halo_icmp_nyit", vec![], hiba(Ty::Int)),
        ("halo", "icmp_kuld") => ("halo_icmp_kuld", vec![Ty::Int, s(), Ty::Bajtok], semmi()),
        ("halo", "icmp_fogad") => ("halo_icmp_fogad", vec![Ty::Int, Ty::Int], hiba(Ty::Bajtok)),
        ("halo", "ttl") => ("halo_ttl", vec![Ty::Int], Ty::Int),
        ("halo", "szoras") => ("halo_szoras", vec![Ty::Int, Ty::Bool], semmi()),
        ("halo", "eszkozhoz_kot") => ("halo_eszkozhoz_kot", vec![Ty::Int, s()], semmi()),
        ("halo", "felulet_fel") => ("halo_felulet_fel", vec![s()], semmi()),
        ("halo", "felulet_le") => ("halo_felulet_le", vec![s()], semmi()),
        ("halo", "cim_beallit") => ("halo_cim_beallit", vec![s(), s(), Ty::Int], semmi()),
        ("halo", "ut_beallit") => ("halo_ut_beallit", vec![s()], semmi()),
        ("halo", "feluletek") => ("halo_feluletek", vec![], Ty::List(Box::new(s()))),
        ("halo", "mac") => ("halo_mac", vec![s()], hiba(Ty::Bajtok)),
        ("halo", "felulet_cime") => ("halo_felulet_cime", vec![s()], s()),
        _ => return None,
    })
}

fn builtin_exists(module: &str, name: &str) -> bool {
    if module == "bit" && crate::bitops::lookup(name).is_some() {
        return true;
    }
    if module == "rendszer" && JELZESEK.iter().any(|(n, _)| *n == name) {
        return true;
    }
    if module == "bpf" && BPF_KONSTANSOK.iter().any(|(n, _)| *n == name) {
        return true;
    }
    if rendszer_fn(module, name).is_some() || (module, name) == ("rendszer", "vedett") {
        return true;
    }
    matches!(
        (module, name),
        ("io", "print" | "sor" | "argumentumok" | "kilep")
            | ("ido", "var" | "utana" | "most" | "mind")
            | ("fajl", "olvas" | "ir" | "letezik" | "olvas_bajtok" | "ir_bajtok")
            | ("rendszer", "indit" | "fut" | "leallit" | "futtat" | "kimenet")
            | ("gpu", "map" | "reduce" | "zip" | "elerheto" | "eszkoz")
            | ("bit", "szoveg" | "ertek")
            | ("bpf", "betolt" | "levalaszt" | "pid" | "uid" | "ido" | "cpu" | "veletlen" | "gyuru")
            | (
                "math",
                "gyok" | "hatvany" | "sin" | "cos" | "tan" | "ln" | "exp" | "lefele" | "felfele" | "kerekit"
                    | "abs" | "min" | "max" | "veletlen" | "veletlen_egesz" | "PI" | "E"
            )
    )
}

/// RtCall: az eredmény 64 bites mintaként jön vissza (pl. tetszőleges típusú szótárérték).
pub const RET_BITS: u32 = 1 << 31;

/// Beépített modul konstansa.
/// A rendszer modul jelzéskonstansai (Linux, x86-64).
pub const JELZESEK: &[(&str, i64)] = &[("SIGHUP", 1), ("SIGINT", 2), ("SIGQUIT", 3), ("SIGKILL", 9), ("SIGUSR1", 10), ("SIGUSR2", 12), ("SIGPIPE", 13), ("SIGALRM", 14), ("SIGTERM", 15), ("SIGCHLD", 17), ("SIGCONT", 18), ("SIGSTOP", 19), ("SIGTSTP", 20), ("SIGWINCH", 28), ("SIGPWR", 30)];

/// A bpf modul konstansai: az XDP-program döntései (a kernel `enum xdp_action` értékei).
pub const BPF_KONSTANSOK: &[(&str, i64)] =
    &[("MEGSZAKIT", 0), ("ELDOB", 1), ("ATENGED", 2), ("VISSZAKULD", 3), ("ATIRANYIT", 4)];

fn builtin_const(module: &str, name: &str) -> Option<TExpr> {
    if module == "bpf" {
        let (_, v) = BPF_KONSTANSOK.iter().find(|(n, _)| *n == name)?;
        return Some(TExpr { kind: TExprKind::Int(*v), ty: Ty::Int });
    }
    if module == "rendszer" {
        let (_, v) = JELZESEK.iter().find(|(n, _)| *n == name)?;
        return Some(TExpr { kind: TExprKind::Int(*v), ty: Ty::Int });
    }
    let v = match (module, name) {
        ("math", "PI") => std::f64::consts::PI,
        ("math", "E") => std::f64::consts::E,
        _ => return None,
    };
    Some(TExpr { kind: TExprKind::Float(v), ty: Ty::Float })
}

/// String-metódusok: futtatókörnyezeti függvény, paraméterek (a fogadó nélkül), eredmény.
fn str_method(name: &str) -> Option<(&'static str, Vec<Ty>, Ty)> {
    let strs = || Ty::List(Box::new(Ty::Str));
    Some(match name {
        "bajtok" => ("str_bytes", vec![], Ty::Int),
        "szelet" => ("str_slice", vec![Ty::Int, Ty::Int], Ty::Str),
        "keres" => ("str_find", vec![Ty::Str], Ty::Int),
        "tartalmaz" => ("str_contains", vec![Ty::Str], Ty::Bool),
        "kezdodik" => ("str_starts", vec![Ty::Str], Ty::Bool),
        "vegzodik" => ("str_ends", vec![Ty::Str], Ty::Bool),
        "darabol" => ("str_split", vec![Ty::Str], strs()),
        "csere" => ("str_replace", vec![Ty::Str, Ty::Str], Ty::Str),
        "nagybetus" => ("str_upper", vec![], Ty::Str),
        "kisbetus" => ("str_lower", vec![], Ty::Str),
        "levag" => ("str_trim", vec![], Ty::Str),
        "ismetel" => ("str_repeat", vec![Ty::Int], Ty::Str),
        "karakterek" => ("str_chars_list", vec![], strs()),
        "egesz" => ("str_to_int", vec![], Ty::hibas(Ty::Int)),
        "tort" => ("str_to_float", vec![], Ty::hibas(Ty::Float)),
        _ => return None,
    })
}

/// Listametódusok (csak olvasók): függvény, paraméterek, eredmény, elemként átadott paraméterek maszkja.
fn list_method(name: &str, elem: &Ty) -> Option<std::result::Result<(&'static str, Vec<Ty>, Ty, u32), String>> {
    let list = Ty::List(Box::new(elem.clone()));
    Some(Ok(match name {
        "osszefuz" if *elem == Ty::Str => ("list_join", vec![Ty::Str], Ty::Str, 0),
        "osszefuz" => return Some(Err("az osszefuz csak stringlistán hívható".into())),
        "rendez" if matches!(elem, Ty::Int | Ty::Float | Ty::Bool | Ty::Str | Ty::Atom | Ty::Fixed(_) | Ty::F32) => ("list_sorted", vec![], list, 0),
        "rendez" => return Some(Err(format!("'{}' elemű lista nem rendezhető", elem.name()))),
        "megfordit" => ("list_reversed", vec![], list, 0),
        "tartalmaz" => ("list_contains", vec![elem.clone()], Ty::Bool, 0b10),
        "keres" => ("list_index", vec![elem.clone()], Ty::Int, 0b10),
        "szelet" => ("list_slice", vec![Ty::Int, Ty::Int], list, 0),
        _ => return None,
    }))
}

/// Egy modul importjai: modulnevek és előtag nélkül importált nevek.
#[derive(Default)]
struct Imports {
    aliases: HashMap<String, Target>,
    names: HashMap<String, Target>,
}

/// Generikus függvény sablonja: a példányosítás a sablon moduljában, behelyettesített
/// típusparaméterekkel ellenőrzi a törzset.
struct GenFn<'m> {
    modul: usize,
    ast: &'m Function,
    symbol: String,
}

struct GenRec<'m> {
    modul: usize,
    ast: &'m Record,
}

/// Egy generikus függvény példánya: szimbólum, paraméter- és visszatérési típus, async-e.
#[derive(Clone)]
struct FnPeldany {
    symbol: String,
    params: Vec<Ty>,
    ret: Ty,
    is_async: bool,
}

struct Checker<'m> {
    modules: &'m [SourceModule],
    infos: Vec<ModuleInfo>,
    index: HashMap<String, usize>,
    /// a rekordok (a generikus rekordok példányai a függvénytörzsek ellenőrzése közben is
    /// bekerülhetnek, ezért RefCell)
    records: RefCell<Vec<TRecord>>,
    /// melyik modulban definiálták a rekordot (a pont-szintaxis kereséséhez)
    record_module: RefCell<Vec<usize>>,
    /// a modulok importjai (index: a modul sorszáma; a példányosításhoz is kell)
    importok: Vec<Rc<Imports>>,
    gen_fns: Vec<GenFn<'m>>,
    gen_records: Vec<GenRec<'m>>,
    fn_peldanyok: RefCell<HashMap<String, FnPeldany>>,
    rekord_peldanyok: RefCell<HashMap<String, RecordId>>,
    /// rekordpéldány → (sablon, típusargumentumok) (az egyesítéshez)
    peldany_rekord_info: RefCell<HashMap<RecordId, (usize, Vec<Ty>)>>,
    peldany_fuggvenyek: RefCell<Vec<TFunction>>,
    globals: Vec<TGlobal>,
    functions: Vec<TFunction>,
    konyvtarak: std::collections::BTreeSet<String>,
    enums: Vec<TEnum>,
    /// melyik modulban definiálták a felsorolt típust (a pont-szintaxishoz)
    enum_module: Vec<usize>,
    /// a függvények képességei (a képesség-ellenőrzőhöz); a FnChecker-ek írják
    kepessegek: RefCell<HashMap<String, FnKep>>,
    bpf_mapok: Vec<BpfMap>,
    /// modulváltozó → BPF-map sorszáma
    bpf_map_of: HashMap<GlobalId, usize>,
    bpf_programok: Vec<BpfProgram>,
    kell_main: bool,
    /// az `init` blokkok függvényei (modulsorrendben)
    initek: Vec<String>,
}

impl Checker<'_> {
    fn module(&mut self, mi: usize) -> Result<()> {
        let src = &self.modules[mi];
        let ast = &src.ast;
        let is_entry = src.name == ENTRY_MODULE && mi == self.modules.len() - 1;
        self.infos.push(ModuleInfo { name: src.name.clone(), symbols: HashMap::new() });

        let imports = Rc::new(self.imports(ast)?);
        self.importok.push(Rc::clone(&imports));
        let imports: &Imports = &imports;

        // 1. rekordnevek (a mezők hivatkozhatnak később definiált rekordra is)
        let mut record_ids = Vec::new();
        for item in &ast.items {
            let Item::Record(r) = item else { continue };
            self.check_new_name(mi, &imports, &r.name, r.pos)?;
            if !r.tipus_parameterek.is_empty() {
                if r.packed {
                    return Err(CompileError::new(r.pos, "packed record nem lehet generikus"));
                }
                let idx = self.gen_records.len();
                self.gen_records.push(GenRec { modul: mi, ast: r });
                self.infos[mi].symbols.insert(r.name.clone(), Symbol::GenRecord { idx, public: r.public });
                continue;
            }
            let id = self.records.get_mut().len();
            self.records.get_mut().push(TRecord {
                symbol: format!("{}.{}", src.name, r.name),
                name: r.name.clone(),
                fields: Vec::new(),
                valtozat: false,
                packed: r.packed,
            });
            self.record_module.get_mut().push(mi);
            self.infos[mi].symbols.insert(r.name.clone(), Symbol::Record { id, public: r.public });
            record_ids.push((id, r));
        }
        // 1/b. felsorolt típusok: a név és a változatok rekordjai (a mezők a 2. lépésben)
        let mut enum_ids = Vec::new();
        for item in &ast.items {
            let Item::Enum(en) = item else { continue };
            self.check_new_name(mi, &imports, &en.name, en.pos)?;
            let id = self.enums.len();
            let mut variants = Vec::new();
            let mut nevek = HashSet::new();
            for v in &en.variants {
                if !nevek.insert(v.name.as_str()) {
                    return Err(CompileError::new(v.pos, format!("ismétlődő változatnév: '{}'", v.name)));
                }
                let rid = self.records.get_mut().len();
                self.records.get_mut().push(TRecord {
                    symbol: format!("{}.{}.{}", src.name, en.name, v.name),
                    name: v.name.clone(),
                    fields: Vec::new(),
                    valtozat: true,
                    packed: false,
                });
                self.record_module.get_mut().push(mi);
                variants.push((v.name.clone(), rid, Vec::new()));
            }
            self.enums.push(TEnum { name: en.name.clone(), variants });
            self.enum_module.push(mi);
            self.infos[mi].symbols.insert(en.name.clone(), Symbol::Enum { id, public: en.public });
            enum_ids.push((id, en));
        }
        // 2. rekordmezők
        for (id, en) in enum_ids {
            for (vi, v) in en.variants.iter().enumerate() {
                let mut seen = HashSet::new();
                let mut fields = vec![(String::new(), Ty::Int)];
                let mut adat = Vec::new();
                for f in &v.fields {
                    if !seen.insert(f.name.as_str()) {
                        return Err(CompileError::new(f.pos, format!("ismétlődő mezőnév: '{}'", f.name)));
                    }
                    let ty = self.resolve_type(mi, &imports, &f.ty)?;
                    if en.public && tartalmaz_mutatot(&ty) {
                        return Err(mutato_kifele(f.pos));
                    }
                    fields.push((f.name.clone(), ty.clone()));
                    adat.push((f.name.clone(), ty));
                }
                let rid = self.enums[id].variants[vi].1;
                self.records.get_mut()[rid].fields = fields;
                self.enums[id].variants[vi].2 = adat;
            }
        }
        for (id, r) in record_ids {
            let mut seen = HashSet::new();
            let mut fields = Vec::new();
            for f in &r.fields {
                if !seen.insert(f.name.as_str()) {
                    return Err(CompileError::new(f.pos, format!("ismétlődő mezőnév: '{}'", f.name)));
                }
                let ty = self.resolve_type(mi, &imports, &f.ty)?;
                if r.public && tartalmaz_mutatot(&ty) {
                    return Err(mutato_kifele(f.pos));
                }
                if r.packed && !matches!(ty, Ty::Fixed(_)) {
                    return Err(CompileError::new(
                        f.ty.pos,
                        format!(
                            "a packed record mezője fix szélességű egész lehet (u8, u16, u32, u64, i8, i16, i32), nem '{}'",
                            ty.name()
                        ),
                    ));
                }
                fields.push((f.name.clone(), ty));
            }
            self.records.get_mut()[id].fields = fields;
            if r.packed {
                let f = packed_olvaso(&self.records.get_mut()[id], id);
                self.functions.push(f);
            }
        }

        // 3. függvényszignatúrák (a függvények sorrendje tetszőleges)
        for item in &ast.items {
            let Item::Function(f) = item else { continue };
            self.check_new_name(mi, &imports, &f.name, f.pos)?;
            if !f.tipus_parameterek.is_empty() {
                if f.bpf.is_some() {
                    return Err(CompileError::new(f.pos, "BPF-program nem lehet generikus"));
                }
                if is_entry && f.name == "main" {
                    return Err(CompileError::new(f.pos, "a 'main' nem lehet generikus"));
                }
                let idx = self.gen_fns.len();
                self.gen_fns.push(GenFn { modul: mi, ast: f, symbol: format!("{}.{}", src.name, f.name) });
                self.infos[mi].symbols.insert(f.name.clone(), Symbol::GenFn { idx, public: f.public });
                continue;
            }
            let params = f
                .params
                .iter()
                .map(|p| self.resolve_type(mi, &imports, &p.ty))
                .collect::<Result<Vec<_>>>()?;
            let ret = match &f.ret {
                Some(t) => self.resolve_type(mi, &imports, t)?,
                None => Ty::Void,
            };
            if f.public && (params.iter().any(tartalmaz_mutatot) || tartalmaz_mutatot(&ret)) {
                return Err(mutato_kifele(f.pos));
            }
            let is_entry_main = is_entry && f.name == "main";
            let bpf_tipus = match &f.bpf {
                Some((tipus, jpos)) => {
                    let symbol = format!("{}.{}", src.name, f.name);
                    self.bpf_program(tipus, *jpos, f, &params, &ret, &symbol)?;
                    Some(tipus.clone())
                }
                None => None,
            };
            if is_entry_main && (!params.is_empty() || ret != Ty::Void || f.is_async) {
                return Err(CompileError::new(
                    f.pos,
                    "a 'main' függvénynek nem lehet paramétere és visszatérési típusa, és nem lehet async (await benne is használható)",
                ));
            }
            let info = FnInfo {
                symbol: format!("{}.{}", src.name, f.name),
                params,
                ret,
                public: f.public,
                is_entry_main,
                is_async: f.is_async,
                kulso: None,
                bpf: bpf_tipus,
            };
            self.infos[mi].symbols.insert(f.name.clone(), Symbol::Function(info));
        }
        // 3/b. extern (C) függvények
        for item in &ast.items {
            let Item::Extern(x) = item else { continue };
            if !ast.unsafe_ {
                return Err(CompileError::new(
                    x.pos,
                    "extern függvény csak unsafe module-ban deklarálható (a fájl első sora: unsafe module <név>)",
                ));
            }
            self.check_new_name(mi, &imports, &x.name, x.pos)?;
            let mut params = Vec::new();
            for p in &x.params {
                let t = self.resolve_type(mi, &imports, &p.ty)?;
                if !matches!(t, Ty::Int | Ty::Fixed(_) | Ty::Float | Ty::F32 | Ty::Bool | Ty::Mutato | Ty::Str | Ty::Bajtok) {
                    return Err(CompileError::new(
                        p.ty.pos,
                        format!("extern paraméter szám, bool, mutato, string vagy bajtok lehet, nem '{}'", t.name()),
                    ));
                }
                params.push(t);
            }
            let ret = match &x.ret {
                Some(t) => {
                    let r = self.resolve_type(mi, &imports, t)?;
                    if !matches!(r, Ty::Int | Ty::Fixed(_) | Ty::Float | Ty::F32 | Ty::Bool | Ty::Mutato) {
                        return Err(CompileError::new(
                            t.pos,
                            format!(
                                "extern eredménye szám, bool vagy mutato lehet, nem '{}' (C-szöveghez: mutato és memoria.szoveg)",
                                r.name()
                            ),
                        ));
                    }
                    r
                }
                None => Ty::Void,
            };
            if x.konyvtar != "C" {
                self.konyvtarak.insert(x.konyvtar.clone());
            }
            let info = FnInfo {
                symbol: x.name.clone(),
                params,
                ret,
                public: false,
                is_entry_main: false,
                is_async: false,
                kulso: Some(x.konyvtar.clone()),
                bpf: None,
            };
            self.infos[mi].symbols.insert(x.name.clone(), Symbol::Function(info));
        }
        if is_entry && self.kell_main && !matches!(self.infos[mi].symbols.get("main"), Some(Symbol::Function(_))) {
            return Err(CompileError::new(Pos::new(1, 1), "hiányzik a 'main' függvény"));
        }

        // 4. konstansok és modulváltozók, a forrás sorrendjében
        let bpf_modul = ast.items.iter().any(|i| matches!(i, Item::Function(f) if f.bpf.is_some()));
        for item in &ast.items {
            let (b, is_const) = match item {
                Item::Const(b) => (b, true),
                Item::Global(b) => (b, false),
                _ => continue,
            };
            self.check_new_name(mi, &imports, &b.name, b.pos)?;
            // gyűrűpuffer: `esemenyek: bpf.Gyuru[Riasztas] = bpf.gyuru(65536)`
            if let (false, Some(t)) = (is_const, &b.ty) {
                if let Ok(Ty::BpfGyuru(rid, rnev)) = self.resolve_type(mi, &imports, t) {
                    self.gyuru(mi, b, rid, rnev, bpf_modul)?;
                    continue;
                }
            }
            let value = self.const_value(mi, &imports, b, is_const)?;
            let symbol = if is_const {
                Symbol::Const { value, public: b.public }
            } else {
                let id = self.globals.len();
                let ty = value.ty();
                // a BPF-programot tartalmazó modul szótárai BPF-mapek (a kernel és a vezérlő közös adata)
                if let (true, Ty::Map(k, v)) = (bpf_modul, &ty) {
                    let jo = |t: &Ty| matches!(t, Ty::Int | Ty::Fixed(_) | Ty::Bool);
                    if !jo(k) || !jo(v) {
                        return Err(CompileError::new(
                            b.pos,
                            format!(
                                "BPF-modulban a szótár BPF-map lesz: kulcsa és értéke egész szám vagy bool lehet, nem '{}'",
                                ty.name()
                            ),
                        ));
                    }
                    self.bpf_map_of.insert(id, self.bpf_mapok.len());
                    self.bpf_mapok.push(BpfMap {
                        global: id,
                        nev: format!("{}.{}", src.name, b.name),
                        kulcs: (**k).clone(),
                        ertek: (**v).clone(),
                        max: BPF_MAP_MERET,
                        gyuru: None,
                    });
                }
                self.globals.push(TGlobal {
                    symbol: format!("{}.{}", src.name, b.name),
                    ty: ty.clone(),
                    init: value,
                });
                Symbol::Global { id, ty }
            };
            self.infos[mi].symbols.insert(b.name.clone(), symbol);
        }

        // 5. függvénytörzsek
        let mut functions = Vec::new();
        for item in &ast.items {
            let Item::Function(f) = item else { continue };
            if !f.tipus_parameterek.is_empty() {
                continue; // a generikus függvény a hívásainál példányosul
            }
            let Some(Symbol::Function(info)) = self.infos[mi].symbols.get(&f.name) else {
                unreachable!()
            };
            let mut checker = FnChecker::new(self, mi, &imports, info.symbol.clone(), Some(info.ret.clone()), false);
            checker.can_await = info.is_async || info.is_entry_main;
            checker.is_main = info.is_entry_main;
            let (func, lambdas) = checker.function(f, info)?;
            functions.push(func);
            functions.extend(lambdas);
        }
        self.functions.extend(functions);

        // 6. az init blokk: a main-hez hasonlóan await és try is állhat benne (a try hibája
        // leállítja a programot); a kódgenerátor a main elején hívja
        let mut volt: Option<Pos> = None;
        for item in &ast.items {
            let Item::Init(t) = item else { continue };
            if let Some(elso) = volt {
                return Err(CompileError::new(
                    t.pos,
                    format!("egy modulban csak egy init blokk lehet (az első: {}. sor)", elso.line),
                ));
            }
            volt = Some(t.pos);
            let f = Function {
                name: "__init".into(),
                params: Vec::new(),
                ret: None,
                body: t.body.clone(),
                public: false,
                is_async: false,
                bpf: None,
                tipus_parameterek: Vec::new(),
                megkotesek: Vec::new(),
                pos: t.pos,
            };
            let info = FnInfo {
                symbol: format!("{}.__init", src.name),
                params: Vec::new(),
                ret: Ty::Void,
                public: false,
                is_entry_main: false,
                is_async: false,
                kulso: None,
                bpf: None,
            };
            let mut checker = FnChecker::new(self, mi, &imports, info.symbol.clone(), Some(Ty::Void), false);
            checker.can_await = true;
            checker.is_main = true;
            let (func, lambdas) = checker.function(&f, &info)?;
            self.functions.push(func);
            self.functions.extend(lambdas);
            self.initek.push(info.symbol.clone());
        }
        Ok(())
    }

    /// Gyűrűpuffer modulváltozó: BPF-map (RINGBUF) és a natív olvasója (`<név>.fogad(ms) -> T!`).
    fn gyuru(&mut self, mi: usize, b: &Binding, rid: RecordId, rnev: String, bpf_modul: bool) -> Result<()> {
        if !bpf_modul {
            return Err(CompileError::new(b.pos, "gyűrűpuffer csak BPF-programot (@bpf) tartalmazó modulban lehet"));
        }
        // a kezdőérték: bpf.gyuru(méret bájtban)
        let meret = match &b.value.kind {
            ExprKind::Call { callee, args } if matches!(&callee.kind, ExprKind::Field(m, n) if n == "gyuru" && matches!(&m.kind, ExprKind::Name(x) if x == "bpf")) && args.len() == 1 => {
                match args[0].value.kind {
                    ExprKind::Int(n) => n,
                    _ => -1,
                }
            }
            _ => -1,
        };
        if meret < 4096 || meret > (1 << 30) || meret & (meret - 1) != 0 {
            return Err(CompileError::new(
                b.value.pos,
                "a gyűrűpuffer kezdőértéke bpf.gyuru(méret), ahol a méret 4096 és 2^30 közötti kettőhatvány (bájt)",
            ));
        }
        let modnev = self.infos[mi].name.clone();
        let id = self.globals.len();
        let ty = Ty::BpfGyuru(rid, rnev);
        self.globals.push(TGlobal { symbol: format!("{}.{}", modnev, b.name), ty: ty.clone(), init: ConstVal::Int(0) });
        let idx = self.bpf_mapok.len();
        self.bpf_map_of.insert(id, idx);
        let nev = format!("{}.{}", modnev, b.name);
        self.bpf_mapok.push(BpfMap { global: id, nev: nev.clone(), kulcs: Ty::Void, ertek: Ty::Void, max: meret as u32, gyuru: Some(rid) });
        // a natív olvasó: b := try bpf_gyuru_fogad(map, ms); return Rekord.olvas(b, 0)
        let rec_ty = Ty::Record(rid, self.records.get_mut()[rid].name.clone());
        let ret = Ty::hibas(rec_ty);
        let fogad = TExpr {
            kind: TExprKind::RtCall { func: "bpf_gyuru_fogad", args: vec![int_expr(idx as i64), TExpr { kind: TExprKind::Local(0), ty: Ty::Int }], bits: 0 },
            ty: Ty::hibas(Ty::Bajtok),
        };
        let probalt = TExpr { kind: TExprKind::Try { inner: Box::new(fogad), in_main: false, line: b.pos.line }, ty: Ty::Bajtok };
        let olvas = TExpr {
            kind: TExprKind::Call {
                func: format!("{}.olvas", self.records.get_mut()[rid].symbol),
                args: vec![TExpr { kind: TExprKind::Local(1), ty: Ty::Bajtok }, int_expr(0)],
            },
            ty: ret.clone(),
        };
        let hely = |id: LocalId, ty: Ty| TPlace { root: Root::Local(id), root_ty: ty, path: Vec::new() };
        self.functions.push(TFunction {
            symbol: format!("{}.fogad", nev),
            is_main: false,
            params: vec![0],
            locals: vec![Local { name: "ms".into(), ty: Ty::Int }, Local { name: "#adat".into(), ty: Ty::Bajtok }],
            ret,
            body: vec![TStmt::Store(hely(1, Ty::Bajtok), probalt), TStmt::Return(Some(olvas))],
            is_async: false,
            env: None,
            bpf: None,
            csak_bpf: false,
        });
        self.infos[mi].symbols.insert(b.name.clone(), Symbol::Global { id, ty });
        Ok(())
    }

    /// Egy `@bpf("…")` jelölésű függvény szignatúrájának ellenőrzése és nyilvántartásba vétele.
    fn bpf_program(&mut self, tipus: &str, jpos: Pos, f: &Function, params: &[Ty], ret: &Ty, symbol: &str) -> Result<()> {
        let korny = if tipus == "xdp" {
            BpfKorny::Xdp
        } else if tipus.starts_with("tracepoint/") && tipus.split('/').count() == 3 && !tipus.ends_with('/') {
            BpfKorny::Tracepoint
        } else if tipus.strip_prefix("lsm/").is_some_and(|h| !h.is_empty() && h.bytes().all(|c| c.is_ascii_lowercase() || c.is_ascii_digit() || c == b'_')) {
            BpfKorny::Lsm
        } else if let Some(v) = tipus.strip_prefix("sched_ext/") {
            if !SCX_VISSZAHIVASOK.contains(&v) {
                return Err(CompileError::new(
                    jpos,
                    format!("ismeretlen sched_ext-visszahívás: '{}' (létezik: {})", v, SCX_VISSZAHIVASOK.join(", ")),
                ));
            }
            BpfKorny::Utemezo
        } else {
            return Err(CompileError::new(
                jpos,
                format!(
                    "ismeretlen BPF-programtípus: '{}' (létezik: \"xdp\", \"tracepoint/<kategória>/<név>\", \"lsm/<horog>\", \"sched_ext/<visszahívás>\")",
                    tipus
                ),
            ));
        };
        if f.is_async {
            return Err(CompileError::new(f.pos, "BPF-program nem lehet async"));
        }
        if params != [Ty::BpfKorny(korny)] {
            return Err(CompileError::new(
                f.pos,
                format!(
                    "a @bpf(\"{}\") függvény egyetlen paramétere {} típusú (pl. fn {}(k: {}) -> int)",
                    tipus,
                    korny.nev(),
                    f.name,
                    korny.nev()
                ),
            ));
        }
        if *ret != Ty::Int {
            return Err(CompileError::new(
                f.pos,
                "a BPF-program visszatérési típusa int (XDP-nél a döntés: bpf.ATENGED, bpf.ELDOB …)",
            ));
        }
        self.bpf_programok.push(BpfProgram { func: symbol.to_string(), tipus: tipus.to_string() });
        Ok(())
    }

    /// A `use` sorok feldolgozása.
    fn imports(&self, ast: &Module) -> Result<Imports> {
        let mut imports = Imports::default();
        for u in &ast.uses {
            let dotted = u.path.join(".");
            if dotted == "memoria" && !ast.unsafe_ {
                return Err(CompileError::new(
                    u.pos,
                    "a memoria modul (nyers memória) csak unsafe module-ban használható",
                ));
            }
            // a betöltött saját modul elfedi az azonos nevű beépítettet
            let target = match (self.index.get(&dotted), BUILTIN_MODULES.iter().find(|b| **b == dotted)) {
                (Some(j), _) => Target::Module(*j),
                (None, Some(b)) => Target::Builtin(b),
                (None, None) => unreachable!("a betöltő minden modult betöltött"),
            };
            let local = u.local_name().to_string();
            if is_reserved(&local) {
                return Err(CompileError::new(u.pos, format!("a(z) '{}' foglalt név, nem lehet modulnév", local)));
            }
            if imports.aliases.insert(local.clone(), target).is_some() {
                return Err(CompileError::new(
                    u.pos,
                    format!("a(z) '{}' modulnév már foglalt ebben a fájlban (használj 'as'-t)", local),
                ));
            }
            for (name, pos) in &u.names {
                let exists = match target {
                    Target::Builtin(m) => builtin_exists(m, name),
                    Target::Module(j) => match self.infos[j].symbols.get(name) {
                        Some(sym) if sym.is_public() => true,
                        Some(_) => return Err(private_error(name, &dotted, *pos)),
                        None => false,
                    },
                };
                if !exists {
                    return Err(CompileError::new(
                        *pos,
                        format!("a(z) '{}' modulban nincs '{}' nevű elem", dotted, name),
                    ));
                }
                if imports.aliases.contains_key(name) || imports.names.insert(name.clone(), target).is_some() {
                    return Err(CompileError::new(*pos, format!("a(z) '{}' név már importálva van", name)));
                }
            }
        }
        Ok(imports)
    }

    /// Új modulszintű név: nem ütközhet foglalt névvel, más elemmel vagy importtal.
    fn check_new_name(&self, mi: usize, imports: &Imports, name: &str, pos: Pos) -> Result<()> {
        if is_reserved(name) {
            return Err(CompileError::new(pos, format!("a(z) '{}' foglalt név (típus vagy beépített függvény)", name)));
        }
        if self.infos[mi].symbols.contains_key(name) {
            return Err(CompileError::new(pos, format!("a(z) '{}' már definiálva van ebben a modulban", name)));
        }
        if imports.aliases.contains_key(name) || imports.names.contains_key(name) {
            return Err(CompileError::new(pos, format!("a(z) '{}' ütközik egy importált névvel", name)));
        }
        Ok(())
    }

    fn resolve_type(&self, mi: usize, imports: &Imports, t: &TypeExpr) -> Result<Ty> {
        self.resolve_type_p(mi, imports, t, &HashMap::new())
    }

    /// Típusfeloldás a típusparaméterek behelyettesítésével (`tp`: név → típus).
    fn resolve_type_p(&self, mi: usize, imports: &Imports, t: &TypeExpr, tp: &HashMap<String, Ty>) -> Result<Ty> {
        let resolve_type = |mi: usize, imports: &Imports, t: &TypeExpr| self.resolve_type_p(mi, imports, t, tp);
        let path = match &t.kind {
            TypeExprKind::List(inner) => {
                return Ok(Ty::List(Box::new(resolve_type(mi, imports, inner)?)))
            }
            TypeExprKind::Fn(params, ret) => {
                let params = params.iter().map(|p| resolve_type(mi, imports, p)).collect::<Result<Vec<_>>>()?;
                let ret = match ret {
                    Some(r) => resolve_type(mi, imports, r)?,
                    None => Ty::Void,
                };
                return Ok(Ty::Fn(params, Box::new(ret)));
            }
            TypeExprKind::Map(k, v) => {
                let key = resolve_type(mi, imports, k)?;
                if !matches!(key, Ty::Int | Ty::Str | Ty::Bool | Ty::Fixed(_) | Ty::Atom) {
                    return Err(CompileError::new(
                        k.pos,
                        format!("a szótár kulcsa egész szám, string, bool vagy atom lehet, nem '{}'", key.name()),
                    ));
                }
                let value = resolve_type(mi, imports, v)?;
                return Ok(Ty::Map(Box::new(key), Box::new(value)));
            }
            TypeExprKind::Tuple(tagok) => {
                let tys = tagok.iter().map(|x| resolve_type(mi, imports, x)).collect::<Result<Vec<_>>>()?;
                return Ok(Ty::Tuple(tys));
            }
            TypeExprKind::Fallible(inner, hiba) => {
                let inner = match inner {
                    Some(t) => resolve_type(mi, imports, t)?,
                    None => Ty::Void,
                };
                if matches!(inner, Ty::Fallible(..)) {
                    return Err(CompileError::new(t.pos, "a T!! nem értelmes típus"));
                }
                let hiba = match hiba {
                    Some(h) => {
                        let e = resolve_type(mi, imports, h)?;
                        if !matches!(e, Ty::Enum(..) | Ty::Record(..) | Ty::Str) {
                            return Err(CompileError::new(h.pos, format!("a hiba típusa felsorolt típus, rekord vagy szöveg legyen, nem '{}'", e.name())));
                        }
                        e
                    }
                    None => Ty::Str,
                };
                return Ok(Ty::Fallible(Box::new(inner), Box::new(hiba)));
            }
            TypeExprKind::Applied(path, args) => {
                if path.len() == 1 && path[0] == "Task" && args.len() == 1 {
                    return Ok(Ty::Task(Box::new(resolve_type(mi, imports, &args[0])?)));
                }
                if path.len() == 1 && path[0] == "Csatorna" && args.len() == 1 {
                    return Ok(Ty::Csatorna(Box::new(resolve_type(mi, imports, &args[0])?)));
                }
                if let ([m, g], [arg]) = (path.as_slice(), args.as_slice()) {
                    if g == "Gyuru" && imports.aliases.get(m.as_str()) == Some(&Target::Builtin("bpf")) {
                        let elem = resolve_type(mi, imports, arg)?;
                        return match elem {
                            Ty::Record(rid, n) if self.records.borrow()[rid].packed => Ok(Ty::BpfGyuru(rid, n)),
                            other => Err(CompileError::new(
                                arg.pos,
                                format!("a gyűrűpuffer eleme packed record legyen, nem '{}'", other.name()),
                            )),
                        };
                    }
                }
                let sym = match path.as_slice() {
                    [name] => self.lookup_unqualified(mi, imports, name),
                    [module, name] => self.lookup_qualified(imports, module, name, t.pos)?,
                    _ => None,
                };
                if let Some(Symbol::GenRecord { idx, .. }) = sym {
                    let tys = args.iter().map(|a| resolve_type(mi, imports, a)).collect::<Result<Vec<_>>>()?;
                    let id = self.rekord_peldany(*idx, tys, t.pos)?;
                    return Ok(Ty::Record(id, self.records.borrow()[id].name.clone()));
                }
                return Err(CompileError::new(
                    t.pos,
                    format!("ismeretlen paraméterezett típus: '{}[...]' (létezik: Task[T], Csatorna[T])", path.join(".")),
                ));
            }
            TypeExprKind::Named(path) => path,
        };
        let sym = match path.as_slice() {
            [name] => {
                if let Some(ty) = tp.get(name) {
                    return Ok(ty.clone());
                }
                if let Some(ty) = Ty::from_name(name) {
                    return Ok(ty);
                }
                if name == "Task" {
                    return Ok(Ty::Task(Box::new(Ty::Void)));
                }
                // a `bajtok` környezetfüggő név: típus, hacsak nincs ilyen nevű saját rekord
                let sym = self.lookup_unqualified(mi, imports, name);
                if name == "mutato" && !matches!(sym, Some(Symbol::Record { .. })) {
                    if !self.modules[mi].ast.unsafe_ {
                        return Err(CompileError::new(
                            t.pos,
                            "a 'mutato' (nyers C-mutató) csak unsafe module-ban használható",
                        ));
                    }
                    return Ok(Ty::Mutato);
                }
                if name == "bajtok" && !matches!(sym, Some(Symbol::Record { .. })) {
                    return Ok(Ty::Bajtok);
                }
                if name == "atom" && !matches!(sym, Some(Symbol::Record { .. })) {
                    return Ok(Ty::Atom);
                }
                sym
            }
            [module, name] if imports.aliases.get(module.as_str()) == Some(&Target::Builtin("bpf")) => {
                return match name.as_str() {
                    "Xdp" => Ok(Ty::BpfKorny(BpfKorny::Xdp)),
                    "Tracepoint" => Ok(Ty::BpfKorny(BpfKorny::Tracepoint)),
                    "Lsm" => Ok(Ty::BpfKorny(BpfKorny::Lsm)),
                    "Utemezo" => Ok(Ty::BpfKorny(BpfKorny::Utemezo)),
                    "Ut" => Ok(Ty::BpfUt),
                    _ => Err(CompileError::new(
                        t.pos,
                        format!("ismeretlen típus: 'bpf.{}' (létezik: bpf.Xdp, bpf.Tracepoint, bpf.Lsm, bpf.Utemezo, bpf.Ut, bpf.Gyuru[T])", name),
                    )),
                };
            }
            [module, name] => self.lookup_qualified(imports, module, name, t.pos)?,
            _ => None,
        };
        match sym {
            Some(Symbol::Record { id, .. }) => Ok(Ty::Record(*id, self.records.borrow()[*id].name.clone())),
            Some(Symbol::GenRecord { idx, .. }) => Err(CompileError::new(
                t.pos,
                format!(
                    "a(z) '{}' generikus rekord: add meg a típusparamétereit, pl. {}[{}]",
                    path.join("."),
                    path.join("."),
                    self.gen_records[*idx].ast.tipus_parameterek.iter().map(|_| "int").collect::<Vec<_>>().join(", ")
                ),
            )),
            Some(Symbol::Enum { id, .. }) => Ok(Ty::Enum(*id, self.enums[*id].name.clone())),
            _ => Err(CompileError::new(
                t.pos,
                format!(
                    "ismeretlen típus: '{}' (beépítettek: int, float, bool, string, [T]; vagy rekord)",
                    path.join(".")
                ),
            )),
        }
    }

    /// A sablon egy típusa (`te`) és egy tényleges típus egyesítése: a típusparaméterek értéke
    /// a `subst`-ba kerül. Az eltérő szerkezet itt nem hiba (azt a hívás típusellenőrzése jelzi).
    fn egyesit(&self, te: &TypeExpr, t: &Ty, tparams: &[String], subst: &mut HashMap<String, Ty>) -> std::result::Result<(), String> {
        match (&te.kind, t) {
            (_, Ty::Unknown) => Ok(()),
            (TypeExprKind::Named(p), _) if p.len() == 1 && tparams.contains(&p[0]) => match subst.get(&p[0]) {
                Some(korabbi) if korabbi != t => Err(format!(
                    "a(z) '{}' típusparaméter itt '{}' lenne, de egy korábbi argumentum szerint '{}'",
                    p[0],
                    t.name(),
                    korabbi.name()
                )),
                Some(_) => Ok(()),
                None => {
                    subst.insert(p[0].clone(), t.clone());
                    Ok(())
                }
            },
            (TypeExprKind::List(a), Ty::List(b)) => self.egyesit(a, b, tparams, subst),
            (TypeExprKind::Map(k, v), Ty::Map(tk, tv)) => {
                self.egyesit(k, tk, tparams, subst)?;
                self.egyesit(v, tv, tparams, subst)
            }
            (TypeExprKind::Fn(ps, r), Ty::Fn(tps, tr)) if ps.len() == tps.len() => {
                for (a, b) in ps.iter().zip(tps) {
                    self.egyesit(a, b, tparams, subst)?;
                }
                match r {
                    Some(r) => self.egyesit(r, tr, tparams, subst),
                    None => Ok(()),
                }
            }
            (TypeExprKind::Fallible(Some(a), _), Ty::Fallible(b, _)) => self.egyesit(a, b, tparams, subst),
            (TypeExprKind::Tuple(xs), Ty::Tuple(ts)) if xs.len() == ts.len() => {
                for (a, b) in xs.iter().zip(ts) {
                    self.egyesit(a, b, tparams, subst)?;
                }
                Ok(())
            }
            (TypeExprKind::Applied(path, args), _) => match (path.as_slice(), t) {
                ([n], Ty::Task(b)) if n == "Task" && args.len() == 1 => self.egyesit(&args[0], b, tparams, subst),
                ([n], Ty::Csatorna(b)) if n == "Csatorna" && args.len() == 1 => self.egyesit(&args[0], b, tparams, subst),
                (_, Ty::Record(id, _)) => {
                    let info = self.peldany_rekord_info.borrow().get(id).cloned();
                    if let Some((_, targs)) = info {
                        for (a, b) in args.iter().zip(&targs) {
                            self.egyesit(a, b, tparams, subst)?;
                        }
                    }
                    Ok(())
                }
                _ => Ok(()),
            },
            _ => Ok(()),
        }
    }

    /// Generikus rekord példánya a típusargumentumokkal (gyorsítótárazva).
    fn rekord_peldany(&self, gi: usize, args: Vec<Ty>, pos: Pos) -> Result<RecordId> {
        let g = &self.gen_records[gi];
        let tparams = &g.ast.tipus_parameterek;
        if args.len() != tparams.len() {
            return Err(CompileError::new(
                pos,
                format!("a(z) '{}' rekordnak {} típusparamétere van, nem {}", g.ast.name, tparams.len(), args.len()),
            ));
        }
        megkotes_ellenoriz(tparams, &g.ast.megkotesek, &args, &g.ast.name, pos)?;
        let nev = format!("{}[{}]", g.ast.name, args.iter().map(|t| t.name()).collect::<Vec<_>>().join(", "));
        let symbol = format!("{}.{}", self.infos[g.modul].name, nev);
        if let Some(id) = self.rekord_peldanyok.borrow().get(&symbol) {
            return Ok(*id);
        }
        let id = {
            let mut recs = self.records.borrow_mut();
            recs.push(TRecord { symbol: symbol.clone(), name: nev, fields: Vec::new(), valtozat: false, packed: false });
            recs.len() - 1
        };
        self.record_module.borrow_mut().push(g.modul);
        self.rekord_peldanyok.borrow_mut().insert(symbol, id);
        self.peldany_rekord_info.borrow_mut().insert(id, (gi, args.clone()));
        let tp: HashMap<String, Ty> = tparams.iter().cloned().zip(args).collect();
        let imports = &self.importok[g.modul];
        let mut fields = Vec::new();
        let mut seen = HashSet::new();
        for f in &g.ast.fields {
            if !seen.insert(f.name.as_str()) {
                return Err(CompileError::new(f.pos, format!("ismétlődő mezőnév: '{}'", f.name)).modulban(g.modul));
            }
            let ty = self.resolve_type_p(g.modul, imports, &f.ty, &tp).map_err(|e| e.modulban(g.modul))?;
            fields.push((f.name.clone(), ty));
        }
        self.records.borrow_mut()[id].fields = fields;
        Ok(id)
    }

    /// Generikus függvény példánya a típusargumentumokkal: a törzs itt, a sablon moduljában,
    /// a behelyettesített típusokkal ellenőrződik (egyszer típuskombinációnként).
    fn fn_peldany<'a>(&'a self, gi: usize, args: Vec<Ty>) -> Result<FnPeldany> {
        let g = &self.gen_fns[gi];
        let symbol = format!("{}[{}]", g.symbol, args.iter().map(|t| t.name()).collect::<Vec<_>>().join(", "));
        if let Some(p) = self.fn_peldanyok.borrow().get(&symbol) {
            return Ok(p.clone());
        }
        let tp: HashMap<String, Ty> = g.ast.tipus_parameterek.iter().cloned().zip(args).collect();
        let imports: &'a Imports = &self.importok[g.modul];
        let params = g
            .ast
            .params
            .iter()
            .map(|p| self.resolve_type_p(g.modul, imports, &p.ty, &tp))
            .collect::<Result<Vec<_>>>()
            .map_err(|e| e.modulban(g.modul))?;
        let ret = match &g.ast.ret {
            Some(t) => self.resolve_type_p(g.modul, imports, t, &tp).map_err(|e| e.modulban(g.modul))?,
            None => Ty::Void,
        };
        let peldany = FnPeldany { symbol: symbol.clone(), params: params.clone(), ret: ret.clone(), is_async: g.ast.is_async };
        // előbb a gyorsítótárba: a rekurzív hívás már a kész példányt találja
        self.fn_peldanyok.borrow_mut().insert(symbol.clone(), peldany.clone());
        let info = FnInfo {
            symbol: symbol.clone(),
            params,
            ret: ret.clone(),
            public: g.ast.public,
            is_entry_main: false,
            is_async: g.ast.is_async,
            kulso: None,
            bpf: None,
        };
        let mut checker = FnChecker::new(self, g.modul, imports, symbol.clone(), Some(ret), false);
        checker.tp = tp;
        checker.can_await = g.ast.is_async;
        let (func, lambdas) = checker.function(g.ast, &info).map_err(|mut e| {
            if e.modul.is_none() {
                e.msg = format!("{} (a(z) '{}' példányában)", e.msg, kepesseg::rovid(&symbol).replace("]", "]"));
            }
            e.modulban(g.modul)
        })?;
        let mut kesz = self.peldany_fuggvenyek.borrow_mut();
        kesz.push(func);
        kesz.extend(lambdas);
        Ok(peldany)
    }

    /// Konstans vagy modulváltozó kezdőértékének kiszámítása fordításkor.
    fn const_value(&self, mi: usize, imports: &Imports, b: &Binding, is_const: bool) -> Result<ConstVal> {
        let mut checker = FnChecker::new(self, mi, imports, String::new(), Some(Ty::Void), true);
        let ann = match &b.ty {
            Some(t) => Some(self.resolve_type(mi, imports, t)?),
            None => None,
        };
        let v = checker.value_expect(&b.value, ann.as_ref())?;
        if let Some(t) = &ann {
            expect(&v, t, b.value.pos)?;
        }
        fold(&v).map_err(|msg| {
            let what = if is_const { "a konstans értéke" } else { "a modulváltozó kezdőértéke" };
            CompileError::new(b.value.pos, format!("{}: {}", what, msg))
        })
    }

    /// Modulszintű név feloldása egy modulban: saját elem vagy előtag nélkül importált név.
    fn lookup_unqualified(&self, mi: usize, imports: &Imports, name: &str) -> Option<&Symbol> {
        if let Some(sym) = self.infos[mi].symbols.get(name) {
            return Some(sym);
        }
        match imports.names.get(name) {
            Some(Target::Module(j)) => self.infos[*j].symbols.get(name),
            _ => None,
        }
    }

    /// `modul.nev` feloldása; `Ok(None)`, ha a modul a beépített `io`.
    fn lookup_qualified(&self, imports: &Imports, module: &str, name: &str, pos: Pos) -> Result<Option<&Symbol>> {
        match imports.aliases.get(module) {
            None => Err(CompileError::new(
                pos,
                format!("ismeretlen modul: '{}' (importáld: use {})", module, module),
            )),
            Some(Target::Builtin(_)) => Ok(None),
            Some(Target::Module(j)) => {
                let info = &self.infos[*j];
                match info.symbols.get(name) {
                    Some(sym) if sym.is_public() => Ok(Some(sym)),
                    Some(_) => Err(private_error(name, &info.name, pos)),
                    None => Err(CompileError::new(
                        pos,
                        format!("a(z) '{}' modulban nincs '{}' nevű elem", info.name, name),
                    )),
                }
            }
        }
    }
}

/// Beépített nevek, amelyek nem használhatók saját névként.
fn is_reserved(name: &str) -> bool {
    Ty::from_name(name).is_some() || matches!(name, "len" | "Task" | "hiba")
}

fn private_error(name: &str, module: &str, pos: Pos) -> CompileError {
    CompileError::new(
        pos,
        format!("a(z) '{}' privát a(z) '{}' modulban (kívülről csak 'pub' elem érhető el)", name, module),
    )
}

// ---- függvénytörzsek és kifejezések ----

struct FnChecker<'a, 'm> {
    program: &'a Checker<'m>,
    module: usize,
    imports: &'a Imports,
    /// a függvény teljes neve (a lambdák ebből kapnak egyedi nevet)
    symbol: String,
    locals: Vec<Local>,
    scopes: Vec<HashMap<String, LocalId>>,
    /// visszatérési típus; `None`: lambdánál az első `return`-ből kikövetkeztetendő
    ret: Option<Ty>,
    /// Konstans kifejezés ellenőrzése: nincs változó és függvényhívás.
    const_ctx: bool,
    /// Lambdánál: a tartalmazó függvény(ek)ben látható változók (elkapható nevek).
    outer: HashMap<String, Ty>,
    /// Lambdánál: az elkapott változók (név, helyi azonosító) az elkapás sorrendjében.
    captures: Vec<(String, LocalId)>,
    /// Az elkapott (érték szerint másolt, nem írható) helyi változók.
    captured: HashSet<LocalId>,
    /// A törzsben létrehozott lambdák függvényei.
    lambdas: Vec<TFunction>,
    /// Használható-e `await` (async függvényben és a main-ben).
    can_await: bool,
    /// Hány ciklus belsejében vagyunk (break / continue ellenőrzéséhez).
    loop_depth: usize,
    /// Ez a program main függvénye (ott a try hibája leállítja a programot).
    is_main: bool,
    /// Az éppen ellenőrzött kifejezés egy utasítás legkülső kifejezése-e (try / else csak ott állhat).
    top_level: bool,
    /// a függvény képességei (a képesség-ellenőrzőhöz)
    kep: FnKep,
    /// generikus függvény példányában a típusparaméterek értéke
    tp: HashMap<String, Ty>,
    /// az első `t.get()` / `t.wait()` helye (3.5): sima függvényben modulállapottal figyelmeztetés
    get_hely: Option<Pos>,
}

/// Egy hívás feloldott célpontja.
enum Callee<'a> {
    /// Függvény; pont-szintaxisnál a fogadó az első argumentum.
    Function(&'a FnInfo, Option<TExpr>),
    Cast(Ty),
    Record(RecordId),
    Len(Option<TExpr>),
    Push(TPlace, Ty),
    Pop(TPlace, Ty),
    /// Függvényérték (változó, mező, kifejezés eredménye) hívása.
    Value(TExpr),
    /// Beépített listafüggvény a fogadó listán (elemtípussal).
    ListOp(ListOp, TExpr, Ty),
    /// Beépített modul függvénye (modul, név).
    Builtin(&'static str, String),
    /// Futtatókörnyezeti metódus (string / lista) a fogadóval.
    /// `sor`: a forrás sora utolsó argumentumként (a futásidejű hibaüzenethez)
    Rt { func: &'static str, recv: TExpr, params: Vec<Ty>, ret: Ty, bits: u32, sor: bool },
    /// Listát helyben módosító metódus.
    ListMut(ListMut, TPlace, Ty),
    /// Felsorolt típus változatának létrehozása: `Enum.Valtozat(…)`.
    Valtozat(usize, String),
    /// packed record függvénye: `Nev.olvas(adat, eltolas)`, `Nev.meret()`
    Packed(RecordId, String),
    /// BPF-környezet metódusa (`cs.hossz()`, `tp.u64(16)`); `mezo`: egy állandó eltolást vár
    Bpf { op: BpfOp, recv: TExpr, ret: Ty, mezo: bool },
    /// BPF-map metódusa: (map sorszáma, metódus, kulcstípus)
    BpfMap(usize, String, Ty),
    /// `csatorna(n)` / `csatorna[T](n)`: az elemtípus (ha a forrás megadta)
    Csatorna(Option<Ty>),
    /// `ut.vegzodik("…")` / `ut.kezdodik("…")` a BPF-ben
    BpfUt(BpfOp, TExpr),
    /// generikus függvény: sablon, pont-szintaxisnál a fogadó, kiírt típusargumentum (`f[int](x)`)
    GenFn(usize, Option<TExpr>, Option<Ty>),
    /// generikus rekord létrehozása: sablon, kiírt típusargumentumok
    GenRecord(usize, Option<Vec<Ty>>),
    /// `t.get()` (3.5): blokkoló várakozás a feladatra bármely függvényben (az eredmény típusával)
    TaskGet(TExpr, Ty),
}

impl<'a, 'm> FnChecker<'a, 'm> {
    fn new(
        program: &'a Checker<'m>,
        module: usize,
        imports: &'a Imports,
        symbol: String,
        ret: Option<Ty>,
        const_ctx: bool,
    ) -> Self {
        FnChecker {
            program,
            module,
            imports,
            symbol,
            locals: Vec::new(),
            scopes: vec![HashMap::new()],
            ret,
            const_ctx,
            outer: HashMap::new(),
            captures: Vec::new(),
            captured: HashSet::new(),
            lambdas: Vec::new(),
            can_await: false,
            loop_depth: 0,
            is_main: false,
            top_level: false,
            kep: FnKep::uj(module),
            tp: HashMap::new(),
            get_hely: None,
        }
    }

    /// Egy kifejezés képességeinek és hívásainak feljegyzése (a forrás helyével).
    fn feljegyez(&mut self, e: &TExpr, pos: Pos) {
        if self.const_ctx {
            return;
        }
        let records = &self.program.records;
        for k in kepesseg::kifejezes(e, &|id| records.borrow()[id].packed) {
            self.kep.felvesz(k, pos);
        }
        match &e.kind {
            TExprKind::Call { func, .. } => self.kep.hiv(func, pos),
            // a létrehozott lambda / függvényérték később meghívódhat: a hívási gráfban élként
            // szerepel, így a törzsét is látja az ellenőrzés (pl. egy par_map-ben futó lambdáé)
            TExprKind::Closure { func, .. } | TExprKind::FnRef(func) => self.kep.hiv(func, pos),
            _ => {}
        }
    }

    /// Ha `e` egy BPF-mapként élő modulváltozó neve: a map sorszáma, kulcs- és értéktípusa.
    fn bpf_map(&self, e: &Expr) -> Option<(usize, Ty, Ty)> {
        let ExprKind::Name(n) = &e.kind else { return None };
        if self.is_variable(n) {
            return None;
        }
        let Some(Symbol::Global { id, .. }) = self.program.infos[self.module].symbols.get(n) else { return None };
        let idx = *self.program.bpf_map_of.get(id)?;
        let m = &self.program.bpf_mapok[idx];
        Some((idx, m.kulcs.clone(), m.ertek.clone()))
    }

    /// Packed recordra mutató kifejezés: `Nev` vagy `modul.Nev`.
    fn packed_of(&self, e: &Expr) -> Option<RecordId> {
        let sym = match &e.kind {
            ExprKind::Name(n) if !self.is_variable(n) => self.module_symbol(n),
            ExprKind::Field(base, n) => {
                let m = self.module_alias(base)?;
                self.program.lookup_qualified(self.imports, m, n, e.pos).ok()?
            }
            _ => None,
        };
        match sym {
            Some(Symbol::Record { id, .. }) if self.program.records.borrow()[*id].packed => Some(*id),
            _ => None,
        }
    }

    /// Rejtett (forrásból nem elérhető) helyi változó, pl. a for ciklus számlálója.
    fn hidden_local(&mut self, name: &str, ty: Ty) -> LocalId {
        let id = self.locals.len();
        self.locals.push(Local { name: format!("#{}", name), ty });
        id
    }

    /// `for` ciklus átírása `while` ciklusra rejtett számlálóval.
    fn for_loop(
        &mut self,
        vars: &[(String, Pos)],
        iter: &Expr,
        range_end: Option<&Expr>,
        body: &[Stmt],
        pos: Pos,
    ) -> Result<Vec<TStmt>> {
        let local = |id: LocalId, ty: &Ty| TExpr { kind: TExprKind::Local(id), ty: ty.clone() };
        let store = |id: LocalId, ty: &Ty, v: TExpr| {
            TStmt::Store(TPlace { root: Root::Local(id), root_ty: ty.clone(), path: Vec::new() }, v)
        };
        let int = |v: i64| TExpr { kind: TExprKind::Int(v), ty: Ty::Int };
        let incr = |id: LocalId| {
            let next = TExpr {
                kind: TExprKind::Binary(BinOp::Add, Box::new(local(id, &Ty::Int)), Box::new(int(1)), 0),
                ty: Ty::Int,
            };
            store(id, &Ty::Int, next)
        };
        let less = |a: TExpr, b: TExpr| TExpr { kind: TExprKind::Binary(BinOp::Lt, Box::new(a), Box::new(b), 0), ty: Ty::Bool };

        let mut out = Vec::new();
        let mut start = self.value_expect(iter, None)?;
        if start.ty == Ty::Bajtok && range_end.is_none() {
            // bájtsor: az elemein (u8) megy végig
            let kind = TExprKind::RtCall { func: "bajtok_lista", args: vec![start], bits: 0 };
            start = TExpr { kind, ty: Ty::List(Box::new(u8_ty())) };
        }
        if start.ty == Ty::Str && range_end.is_none() {
            // string: a karakterein megy végig
            let kind = TExprKind::RtCall { func: "str_chars_list", args: vec![start], bits: 0 };
            start = TExpr { kind, ty: Ty::List(Box::new(Ty::Str)) };
        }
        if let (Ty::Csatorna(elem), None) = (start.ty.clone(), range_end) {
            return self.csatorna_ciklus(vars, start, *elem, body, pos);
        }
        self.scopes.push(HashMap::new());
        let mut prologue = Vec::new();
        let cond;
        if let Some(end_expr) = range_end {
            // for i in a..b
            expect(&start, &Ty::Int, iter.pos)?;
            let end = self.value_expect(end_expr, Some(&Ty::Int))?;
            expect(&end, &Ty::Int, end_expr.pos)?;
            if fold(&end).is_err() {
                self.kep.felvesz(Kepesseg::NemKorlatosCiklus("for a..b, ahol b nem fordításkor ismert"), end_expr.pos);
            }
            if vars.len() != 1 {
                return Err(CompileError::new(pos, "tartományon egy ciklusváltozó lehet: for i in a..b"));
            }
            let k = self.hidden_local("k", Ty::Int);
            let veg = self.hidden_local("veg", Ty::Int);
            out.push(store(k, &Ty::Int, start));
            out.push(store(veg, &Ty::Int, end));
            cond = less(local(k, &Ty::Int), local(veg, &Ty::Int));
            let var = self.declare(&vars[0].0, Ty::Int, vars[0].1)?;
            prologue.push(store(var, &Ty::Int, local(k, &Ty::Int)));
            prologue.push(incr(k));
        } else {
            // szótár: a kulcsain megy végig (két változónál a kulcs mellett az érték is)
            let mut map_info = None;
            if let Ty::Map(k, v) = start.ty.clone() {
                let map_ty = start.ty.clone();
                let szotar = self.hidden_local("szotar", map_ty.clone());
                out.push(store(szotar, &map_ty, start));
                let keys = TExprKind::RtCall { func: "map_keys", args: vec![local(szotar, &map_ty)], bits: 0 };
                start = TExpr { kind: keys, ty: Ty::List(k.clone()) };
                map_info = Some((szotar, map_ty, *v));
            }
            let Ty::List(elem) = start.ty.clone() else {
                return Err(CompileError::new(
                    iter.pos,
                    format!("a for ciklus listán, szövegen, szótáron vagy tartományon (a..b) fut, nem '{}' típuson", start.ty.name()),
                ));
            };
            // for x in xs  /  for i, x in xs  /  for k, v in szotar
            let list_ty = start.ty.clone();
            let lista = self.hidden_local("lista", list_ty.clone());
            let i = self.hidden_local("i", Ty::Int);
            out.push(store(lista, &list_ty, start));
            out.push(store(i, &Ty::Int, int(0)));
            let len = TExpr { kind: TExprKind::Len(Box::new(local(lista, &list_ty))), ty: Ty::Int };
            cond = less(local(i, &Ty::Int), len);
            let (index_var, elem_var, value_var) = match (vars, &map_info) {
                ([x], _) => (None, x, None),
                ([k, v], Some(_)) => (None, k, Some(v)),
                ([idx, x], None) => (Some(idx), x, None),
                _ => unreachable!(),
            };
            if let Some((name, vpos)) = index_var {
                let id = self.declare(name, Ty::Int, *vpos)?;
                prologue.push(store(id, &Ty::Int, local(i, &Ty::Int)));
            }
            let x = self.declare(&elem_var.0, *elem.clone(), elem_var.1)?;
            let item = TExpr {
                kind: TExprKind::Index(Box::new(local(lista, &list_ty)), Box::new(local(i, &Ty::Int)), pos.line),
                ty: *elem.clone(),
            };
            prologue.push(store(x, &elem, item));
            if let (Some((name, vpos)), Some((szotar, map_ty, vty))) = (value_var, &map_info) {
                let id = self.declare(name, vty.clone(), *vpos)?;
                let get = TExpr {
                    kind: TExprKind::MapGet(Box::new(local(*szotar, map_ty)), Box::new(local(x, &elem)), pos.line),
                    ty: vty.clone(),
                };
                prologue.push(store(id, vty, get));
            }
            prologue.push(incr(i));
        }
        self.loop_depth += 1;
        let body = self.block(body);
        self.loop_depth -= 1;
        self.scopes.pop();
        prologue.extend(body?);
        out.push(TStmt::While { cond, body: prologue });
        Ok(out)
    }

    /// `for x in cs`: amíg a csatorna nem zárul le (és ki nem ürül), a következő érték:
    /// `while true { x := await cs.fogad() else => break; … }`
    fn csatorna_ciklus(&mut self, vars: &[(String, Pos)], cs: TExpr, elem: Ty, body: &[Stmt], pos: Pos) -> Result<Vec<TStmt>> {
        if !self.can_await {
            return Err(CompileError::new(
                pos,
                "a csatornán futó for ciklus await-tel vár: csak 'async fn' függvényben és a main-ben állhat",
            ));
        }
        if vars.len() != 1 {
            return Err(CompileError::new(pos, "csatornán egy ciklusváltozó lehet: for x in cs"));
        }
        let cs_ty = cs.ty.clone();
        let tarolo = self.hidden_local("csatorna", cs_ty.clone());
        let mut out = vec![TStmt::Store(TPlace { root: Root::Local(tarolo), root_ty: cs_ty.clone(), path: Vec::new() }, cs)];
        self.scopes.push(HashMap::new());
        let x = self.declare(&vars[0].0, elem.clone(), vars[0].1)?;
        let fogad = TExpr {
            kind: TExprKind::RtCall { func: "csatorna_fogad", args: vec![TExpr { kind: TExprKind::Local(tarolo), ty: cs_ty }], bits: 0 },
            ty: Ty::Task(Box::new(Ty::hibas(elem.clone()))),
        };
        let ertek = TExpr { kind: TExprKind::Await(Box::new(fogad)), ty: Ty::hibas(elem.clone()) };
        let kovetkezo = TExpr {
            kind: TExprKind::Else { value: Box::new(ertek), err_local: None, handler: ElseHandler::Block(vec![TStmt::Break], None) },
            ty: elem.clone(),
        };
        let mut torzs = vec![TStmt::Store(TPlace { root: Root::Local(x), root_ty: elem, path: Vec::new() }, kovetkezo)];
        self.loop_depth += 1;
        let b = self.block(body);
        self.loop_depth -= 1;
        self.scopes.pop();
        torzs.extend(b?);
        self.kep.felvesz(Kepesseg::Async, pos);
        out.push(TStmt::While { cond: TExpr { kind: TExprKind::Bool(true), ty: Ty::Bool }, body: torzs });
        Ok(out)
    }

    fn ret_ty(&self) -> Ty {
        self.ret.clone().unwrap_or(Ty::Void)
    }

    /// A függvény és a benne létrehozott lambdák.
    fn function(mut self, f: &Function, info: &FnInfo) -> Result<(TFunction, Vec<TFunction>)> {
        let mut params = Vec::new();
        for (p, ty) in f.params.iter().zip(&info.params) {
            params.push(self.declare(&p.name, ty.clone(), p.pos)?);
        }
        let fallible_void = matches!(self.ret_ty(), Ty::Fallible(v, _) if *v == Ty::Void);
        if self.ret_ty() != Ty::Void && !fallible_void && !always_returns(&f.body) {
            return Err(CompileError::new(
                f.pos,
                format!("a(z) '{}' függvény nem minden ágon ad vissza értéket", f.name),
            ));
        }
        if info.bpf.is_some() {
            self.kep.felvesz(Kepesseg::BpfKorny, f.pos);
        }
        let mut body = self.block(&f.body)?;
        if fallible_void {
            // a `-> !` függvény végére érve: sikeres visszatérés
            body.push(ok_return(self.ret_ty()));
        }
        // a get() / wait() felfüggesztési pont: a modulzárat (az await-hez hasonlóan) elengedi, így
        // a modulváltozót használó sima függvény a várakozás idejére nem atomi
        if let Some(hely) = self.get_hely {
            let allapot = self.kep.elemek.iter().any(|(k, _)| *k == Kepesseg::ModulAllapot);
            if allapot && !info.is_async && !info.is_entry_main {
                let m = &self.program.modules[self.module];
                let w = CompileError::new(
                    hely,
                    format!(
                        "a(z) '{}' modulváltozót használ, és a get() / wait() felfüggesztési pont: a függvény a várakozás alatt nem atomi (más feladat módosíthatja a modulállapotot)",
                        f.name
                    ),
                );
                eprintln!("{}", w.render_as("figyelmeztetés", &m.file.display().to_string(), &m.src));
            }
        }
        self.program.kepessegek.borrow_mut().insert(info.symbol.clone(), std::mem::take(&mut self.kep));
        let func = TFunction {
            symbol: info.symbol.clone(),
            is_main: info.is_entry_main,
            params,
            ret: self.ret_ty(),
            locals: self.locals,
            body,
            is_async: info.is_async,
            env: None,
            bpf: info.bpf.clone(),
            csak_bpf: false,
        };
        Ok((func, self.lambdas))
    }

    // ---- nevek ----

    fn lookup_local(&self, name: &str) -> Option<LocalId> {
        self.scopes.iter().rev().find_map(|s| s.get(name).copied())
    }

    /// Változó-e a név (helyi, vagy lambdában a tartalmazó függvényből elkapható).
    fn is_variable(&self, name: &str) -> bool {
        self.lookup_local(name).is_some() || self.outer.contains_key(name)
    }

    /// Változó feloldása; lambdában a külső változót elkapja (érték szerinti másolat).
    fn resolve_var(&mut self, name: &str) -> Option<LocalId> {
        if let Some(id) = self.lookup_local(name) {
            return Some(id);
        }
        let ty = self.outer.get(name)?.clone();
        let id = self.locals.len();
        self.locals.push(Local { name: name.to_string(), ty });
        self.scopes[0].insert(name.to_string(), id);
        self.captures.push((name.to_string(), id));
        self.captured.insert(id);
        Some(id)
    }

    fn module_symbol(&self, name: &str) -> Option<&'a Symbol> {
        let program: &'a Checker = self.program;
        program.lookup_unqualified(self.module, self.imports, name)
    }

    /// Ha `e` egy (helyi változóval nem takart) modulnév, visszaadja a nevét.
    fn module_alias<'e>(&self, e: &'e Expr) -> Option<&'e str> {
        match &e.kind {
            ExprKind::Name(m) if !self.is_variable(m) && self.imports.aliases.contains_key(m) => {
                Some(m)
            }
            _ => None,
        }
    }

    fn qualified(&self, module: &str, name: &str, pos: Pos) -> Result<Option<&'a Symbol>> {
        let program: &'a Checker = self.program;
        program.lookup_qualified(self.imports, module, name, pos)
    }

    fn declare(&mut self, name: &str, ty: Ty, pos: Pos) -> Result<LocalId> {
        if self.is_variable(name) {
            return Err(CompileError::new(
                pos,
                format!("a(z) '{}' már deklarálva van (felülíráshoz: {} = ...)", name, name),
            ));
        }
        if self.module_symbol(name).is_some() || self.imports.aliases.contains_key(name) {
            return Err(CompileError::new(
                pos,
                format!("a(z) '{}' már létezik modulszinten (nincs árnyékolás, válassz más nevet)", name),
            ));
        }
        if is_reserved(name) {
            return Err(CompileError::new(pos, format!("a(z) '{}' foglalt név, nem lehet változónév", name)));
        }
        let id = self.locals.len();
        self.locals.push(Local { name: name.to_string(), ty });
        self.scopes.last_mut().unwrap().insert(name.to_string(), id);
        Ok(id)
    }

    fn block(&mut self, stmts: &[Stmt]) -> Result<Vec<TStmt>> {
        self.scopes.push(HashMap::new());
        let mut ki = Vec::with_capacity(stmts.len() * 2);
        let mut result = Ok(());
        for s in stmts {
            // a forrássor jelölése (a hibakeresési információhoz)
            ki.push(TStmt::Sor(s.pos.line));
            match self.statement(s) {
                Ok(t) => ki.push(t),
                Err(e) => {
                    result = Err(e);
                    break;
                }
            }
        }
        self.scopes.pop();
        result.map(|_| ki)
    }

    // ---- utasítások ----

    fn statement(&mut self, stmt: &Stmt) -> Result<TStmt> {
        Ok(match &stmt.kind {
            StmtKind::Let { name, ty, value } => {
                let ann = match ty {
                    Some(t) => Some(self.program.resolve_type_p(self.module, self.imports, t, &self.tp)?),
                    None => None,
                };
                self.top_level = true;
                let v = self.value_expect(value, ann.as_ref())?;
                if let Some(t) = &ann {
                    expect(&v, t, value.pos)?;
                }
                // a kezdőérték kiértékelése a deklaráció előtt történik: `x := x + 1` hiba
                let id = self.declare(name, v.ty.clone(), stmt.pos)?;
                let place = TPlace { root: Root::Local(id), root_ty: v.ty.clone(), path: Vec::new() };
                TStmt::Store(place, v)
            }
            StmtKind::Assign { target, value } => {
                if let ExprKind::Index(base, index) = &target.kind {
                    // BPF-map írása: m[k] = v
                    if let Some((idx, k, v)) = self.bpf_map(base) {
                        let key = self.value_expect(index, Some(&k))?;
                        expect(&key, &k, index.pos)?;
                        self.top_level = true;
                        let val = self.value_expect(value, Some(&v))?;
                        expect(&val, &v, value.pos)?;
                        let args = vec![int_expr(idx as i64), key, val, int_expr(stmt.pos.line as i64)];
                        let e = TExpr { kind: TExprKind::RtCall { func: "bpf_map_ir", args, bits: 0 }, ty: Ty::Void };
                        self.feljegyez(&e, target.pos);
                        return Ok(TStmt::Expr(e));
                    }
                    if let Ok((bplace, Ty::Bajtok)) = self.place(base) {
                        let i = self.value_expect(index, Some(&Ty::Int))?;
                        expect(&i, &Ty::Int, index.pos)?;
                        self.top_level = true;
                        let v = self.value_expect(value, Some(&u8_ty()))?;
                        expect(&v, &u8_ty(), value.pos)?;
                        let kind = TExprKind::ListMut { op: ListMut::BajtIr, place: bplace, args: vec![i, v], line: stmt.pos.line };
                        return Ok(TStmt::Expr(TExpr { kind, ty: Ty::Void }));
                    }
                }
                let (place, ty) = self.place(target)?;
                if matches!(place.root, Root::Global(_)) {
                    self.kep.felvesz(Kepesseg::ModulAllapot, target.pos);
                }
                if place.path.iter().any(|a| matches!(a, Access::Field(_))) {
                    self.kep.felvesz(Kepesseg::MezoIras, target.pos);
                }
                self.top_level = true;
                let v = self.value_expect(value, Some(&ty))?;
                expect(&v, &ty, value.pos)?;
                TStmt::Store(place, v)
            }
            StmtKind::Expr(e) => {
                if let ExprKind::Else { value, err, handler } = &e.kind {
                    // utasításként az érték eldobódik: a kezelőnek nem kell tartalékértéket adnia
                    return Ok(TStmt::Expr(self.else_expr(value, err.as_ref(), handler, e.pos, true)?));
                }
                self.top_level = true;
                let v = self.expr(e, None)?;
                if let Ty::Fallible(..) = v.ty {
                    return Err(CompileError::new(
                        e.pos,
                        "a hiba kezeletlen: használd a try-t (továbbadás) vagy az else-t (helyben kezelés)",
                    ));
                }
                TStmt::Expr(v)
            }
            StmtKind::Atiranyit { expr, celok } => {
                // a célok előbb értékelődnek ki (a bash is előbb nyitja meg a fájlokat)
                self.kep.felvesz(Kepesseg::Atiranyitas, celok[0].pos);
                let mut tcelok = Vec::new();
                for c in celok {
                    self.top_level = true;
                    let v = self.value_expect(&c.cel, Some(&Ty::Str))?;
                    if v.ty != Ty::Str {
                        return Err(CompileError::new(
                            c.cel.pos,
                            format!("az átirányítás célja fájlnév (string) kell legyen, nem {}", v.ty.name()),
                        ));
                    }
                    tcelok.push((c.fd, c.hozzafuz, v));
                }
                let belso = self.statement(&Stmt { kind: StmtKind::Expr(expr.clone()), pos: stmt.pos })?;
                TStmt::Atiranyit { celok: tcelok, body: Box::new(belso), line: stmt.pos.line }
            }
            StmtKind::Return(value) if self.ret.is_none() => {
                // lambda kikövetkeztetett visszatérési típussal: az első return dönt
                let v = match value {
                    Some(e) => {
                        self.top_level = true;
                        Some(self.value_expect(e, None)?)
                    }
                    None => None,
                };
                self.ret = Some(v.as_ref().map(|v| v.ty.clone()).unwrap_or(Ty::Void));
                TStmt::Return(v)
            }
            StmtKind::Return(value) => match (value, self.ret_ty()) {
                (None, Ty::Void) => TStmt::Return(None),
                (None, Ty::Fallible(inner, _)) if *inner == Ty::Void => ok_return(self.ret_ty()),
                (Some(e), Ty::Void) => {
                    return Err(CompileError::new(
                        e.pos,
                        "ez a függvény nem ad vissza értéket (nincs '-> típus')",
                    ))
                }
                (None, ret) => {
                    return Err(CompileError::new(
                        stmt.pos,
                        format!("a 'return' után érték kell ({})", ret.name()),
                    ))
                }
                (Some(e), ret) => {
                    self.top_level = true;
                    let v = self.value_expect(e, Some(&ret))?;
                    expect(&v, &ret, e.pos)?;
                    TStmt::Return(Some(v))
                }
            },
            StmtKind::While { cond, body } => {
                self.kep.felvesz(Kepesseg::NemKorlatosCiklus("while"), stmt.pos);
                let cond = self.condition(cond)?;
                self.loop_depth += 1;
                let body = self.block(body);
                self.loop_depth -= 1;
                TStmt::While { cond, body: body? }
            }
            StmtKind::For { vars, iter, range_end, body } => {
                // több utasításra bomlik: egy feltétel nélküli if-blokkba csomagolva adjuk vissza
                let stmts = self.for_loop(vars, iter, range_end.as_ref(), body, stmt.pos)?;
                TStmt::If { branches: Vec::new(), else_body: stmts }
            }
            StmtKind::Break | StmtKind::Continue => {
                if self.loop_depth == 0 {
                    return Err(CompileError::new(stmt.pos, "break / continue csak cikluson belül állhat"));
                }
                if matches!(stmt.kind, StmtKind::Break) { TStmt::Break } else { TStmt::Continue }
            }
            StmtKind::Match { value, arms } => return self.match_stmt(value, arms, stmt.pos),
            StmtKind::LetTuple { names, value } => {
                self.top_level = true;
                let v = self.value_expect(value, None)?;
                let Ty::Tuple(tagok) = v.ty.clone() else {
                    return Err(CompileError::new(value.pos, format!("ennest vár (pl. egy -> (int, string) függvény eredményét), de ez '{}'", v.ty.name())));
                };
                if tagok.len() != names.len() {
                    return Err(CompileError::new(
                        stmt.pos,
                        format!("az ennes {} tagú, de {} név áll a bal oldalon", tagok.len(), names.len()),
                    ));
                }
                let ty = v.ty.clone();
                let tmp = self.hidden_local("__ennes", ty.clone());
                let mut st = vec![TStmt::Store(TPlace { root: Root::Local(tmp), root_ty: ty.clone(), path: Vec::new() }, v)];
                for (i, (n, p)) in names.iter().enumerate() {
                    if n == "_" {
                        continue;
                    }
                    let id = self.declare(n, tagok[i].clone(), *p)?;
                    let ertek = TExpr {
                        kind: TExprKind::Field(Box::new(TExpr { kind: TExprKind::Local(tmp), ty: ty.clone() }), i),
                        ty: tagok[i].clone(),
                    };
                    st.push(TStmt::Store(TPlace { root: Root::Local(id), root_ty: tagok[i].clone(), path: Vec::new() }, ertek));
                }
                TStmt::If { branches: vec![(TExpr { kind: TExprKind::Bool(true), ty: Ty::Bool }, st)], else_body: Vec::new() }
            }
            StmtKind::If { branches, else_body } => {
                let mut tb = Vec::new();
                for (c, b) in branches {
                    tb.push((self.condition(c)?, self.block(b)?));
                }
                let else_body = match else_body {
                    Some(b) => self.block(b)?,
                    None => Vec::new(),
                };
                TStmt::If { branches: tb, else_body }
            }
        })
    }

    /// Írható hely feloldása: változó, mező vagy listaelem (tetszőleges láncban).
    fn place(&mut self, e: &Expr) -> Result<(TPlace, Ty)> {
        match &e.kind {
            ExprKind::Name(name) => {
                if let Some(id) = self.resolve_var(name) {
                    if self.captured.contains(&id) {
                        return Err(CompileError::new(
                            e.pos,
                            format!("a(z) '{}' a lambdán kívüli változó: érték szerint van elkapva, nem írható", name),
                        ));
                    }
                    let ty = self.locals[id].ty.clone();
                    return Ok((TPlace { root: Root::Local(id), root_ty: ty.clone(), path: Vec::new() }, ty));
                }
                let own = self.program.infos[self.module].symbols.get(name);
                let msg = match (own, self.module_symbol(name)) {
                    (Some(Symbol::Global { id, .. }), _) if self.program.bpf_map_of.contains_key(id) => bpf_map_hiba(name),
                    (Some(Symbol::Global { id, ty }), _) => {
                        let place = TPlace { root: Root::Global(*id), root_ty: ty.clone(), path: Vec::new() };
                        return Ok((place, ty.clone()));
                    }
                    (_, Some(Symbol::Const { .. })) => format!("a(z) '{}' konstans, nem írható felül", name),
                    (_, Some(Symbol::Function(_))) => format!("a(z) '{}' függvény, nem írható felül", name),
                    (_, Some(Symbol::Record { .. })) => format!("a(z) '{}' rekordtípus, nem írható felül", name),
                    _ => format!("a(z) '{}' nincs deklarálva (új változó: {} := ...)", name, name),
                };
                Err(CompileError::new(e.pos, msg))
            }
            ExprKind::Field(base, field) => {
                if let Some(m) = self.module_alias(base) {
                    return Err(CompileError::new(
                        e.pos,
                        format!("a(z) '{}.{}' más modul eleme, nem írható felül", m, field),
                    ));
                }
                let (mut place, ty) = self.place(base)?;
                let (idx, fty) = self.field_of(&ty, field, e.pos)?;
                place.path.push(Access::Field(idx));
                Ok((place, fty))
            }
            ExprKind::Index(base, index) => {
                let (mut place, ty) = self.place(base)?;
                if ty == Ty::Str {
                    return Err(CompileError::new(e.pos, "a string nem módosítható; új szöveg: s.szelet(...) + ..."));
                }
                if ty == Ty::Bajtok {
                    return Err(CompileError::new(e.pos, "a bájtsor eleme csak közvetlenül írható: b[i] = x"));
                }
                if let Ty::Map(k, v) = ty {
                    let key = self.value_expect(index, Some(&k))?;
                    expect(&key, &k, index.pos)?;
                    place.path.push(Access::MapKey(key, e.pos.line));
                    return Ok((place, *v));
                }
                let Ty::List(elem) = ty else {
                    return Err(CompileError::new(e.pos, format!("'{}' nem indexelhető", ty.name())));
                };
                let i = self.value_expect(index, Some(&Ty::Int))?;
                expect(&i, &Ty::Int, index.pos)?;
                place.path.push(Access::Index(i, e.pos.line));
                Ok((place, *elem))
            }
            _ => Err(CompileError::new(
                e.pos,
                "értékadás bal oldalán változó, mező (p.x) vagy listaelem (xs[i]) állhat",
            )),
        }
    }

    fn field_of(&self, ty: &Ty, field: &str, pos: Pos) -> Result<(usize, Ty)> {
        let Ty::Record(id, name) = ty else {
            let hint = if matches!(ty, Ty::List(_) | Ty::Str) { " (hossz: len(x))" } else { "" };
            return Err(CompileError::new(
                pos,
                format!("a(z) '{}' típusnak nincsenek mezői{}", ty.name(), hint),
            ));
        };
        let rec = self.program.records.borrow()[*id].clone();
        rec.fields
            .iter()
            .position(|(n, _)| n == field)
            .map(|i| (i, rec.fields[i].1.clone()))
            .ok_or_else(|| CompileError::new(pos, format!("a(z) '{}' rekordnak nincs '{}' mezője", name, field)))
    }

    fn condition(&mut self, e: &Expr) -> Result<TExpr> {
        let v = self.value_expect(e, None)?;
        if v.ty != Ty::Bool {
            return Err(CompileError::new(
                e.pos,
                format!(
                    "a feltételnek 'bool' típusúnak kell lennie, de '{}' (pl. x != 0)",
                    v.ty.name()
                ),
            ));
        }
        Ok(v)
    }

    // ---- kifejezések ----

    /// Értéket adó kifejezés (nem lehet `semmi` típusú). Az `expected` típus segít
    /// kikövetkeztetni például az üres lista (`[]`) elemtípusát.
    fn value_expect(&mut self, e: &Expr, expected: Option<&Ty>) -> Result<TExpr> {
        let v = self.expr(e, expected)?;
        if v.ty == Ty::Void {
            return Err(CompileError::new(e.pos, "a kifejezésnek nincs értéke"));
        }
        // T érték ott, ahol T! kell: sikeres értékként becsomagoljuk
        if let Some(Ty::Fallible(inner, _)) = expected {
            if v.ty == **inner {
                let ty = expected.unwrap().clone();
                return Ok(TExpr { kind: TExprKind::MakeOk(Some(Box::new(v))), ty });
            }
        }
        Ok(v)
    }

    fn expr(&mut self, e: &Expr, expected: Option<&Ty>) -> Result<TExpr> {
        let v = self.expr_belso(e, expected)?;
        self.feljegyez(&v, e.pos);
        Ok(v)
    }

    fn expr_belso(&mut self, e: &Expr, expected: Option<&Ty>) -> Result<TExpr> {
        let top = std::mem::replace(&mut self.top_level, false);
        if matches!(e.kind, ExprKind::Try(_) | ExprKind::Else { .. }) && !top {
            return Err(CompileError::new(
                e.pos,
                "a try / else csak az utasítás legkülső kifejezése lehet (pl. x := try f(), return try f())",
            ));
        }
        let (kind, ty) = match &e.kind {
            ExprKind::Int(v) => match vart_szam(expected) {
                Some(Ty::Fixed(f)) => {
                    let ertek = literal_ertek(*v);
                    if !f.fits(ertek) {
                        return Err(tartomany_hiba(e.pos, ertek, f));
                    }
                    (TExprKind::Int(f.tarolt(ertek)), Ty::Fixed(f))
                }
                _ => (TExprKind::Int(*v), Ty::Int),
            },
            ExprKind::Float(v) => match vart_szam(expected) {
                Some(Ty::F32) => (TExprKind::Float(*v as f32 as f64), Ty::F32),
                _ => (TExprKind::Float(*v), Ty::Float),
            },
            ExprKind::Bool(v) => (TExprKind::Bool(*v), Ty::Bool),
            ExprKind::Str(s) => (TExprKind::Str(s.clone()), Ty::Str),
            ExprKind::Atom(n) => (TExprKind::Static(ConstVal::Atom(n.clone())), Ty::Atom),
            ExprKind::AsyncInditas { halasztott, func, args } => {
                return self.async_inditas(*halasztott, func, args, e.pos);
            }
            ExprKind::Name(name) => {
                if let Some(id) = self.resolve_var(name) {
                    return Ok(TExpr { kind: TExprKind::Local(id), ty: self.locals[id].ty.clone() });
                }
                if self.imports.aliases.contains_key(name) {
                    return Err(CompileError::new(
                        e.pos,
                        format!("a(z) '{}' modul, nem érték (pl. {}.nev)", name, name),
                    ));
                }
                if let Some(Target::Builtin(m)) = self.imports.names.get(name) {
                    if let Some(c) = builtin_const(m, name) {
                        return Ok(c);
                    }
                }
                return self.ertek_szimbolumbol(self.module_symbol(name), name, e.pos);
            }
            ExprKind::Field(base, field) => {
                if let Some(eid) = self.enum_of(base) {
                    return self.valtozat_letrehoz(eid, field, &[], e.pos, false);
                }
                if let Some(m) = self.module_alias(base) {
                    let full = format!("{}.{}", m, field);
                    if let Some(Target::Builtin(bm)) = self.imports.aliases.get(m) {
                        return builtin_const(bm, field)
                            .ok_or_else(|| CompileError::new(e.pos, format!("ismeretlen név: '{}'", full)));
                    }
                    let sym = self.qualified(m, field, e.pos)?;
                    return self.ertek_szimbolumbol(sym, &full, e.pos);
                }
                let b = self.value_expect(base, None)?;
                let (idx, fty) = self.field_of(&b.ty, field, e.pos)?;
                (TExprKind::Field(Box::new(b), idx), fty)
            }
            ExprKind::Index(base, index) => {
                if let Some((idx, _, _)) = self.bpf_map(base) {
                    if self.program.bpf_mapok[idx].gyuru.is_some() {
                        return Err(CompileError::new(e.pos, "a gyűrűpuffer nem indexelhető; kuld(rekord) / fogad(ms)"));
                    }
                }
                if let Some((idx, k, v)) = self.bpf_map(base) {
                    let key = self.value_expect(index, Some(&k))?;
                    expect(&key, &k, index.pos)?;
                    let args = vec![int_expr(idx as i64), key, int_expr(e.pos.line as i64)];
                    return Ok(TExpr { kind: TExprKind::RtCall { func: "bpf_map_olvas", args, bits: 0 }, ty: v });
                }
                let b = self.value_expect(base, None)?;
                if let Ty::Map(k, v) = b.ty.clone() {
                    let key = self.value_expect(index, Some(&k))?;
                    expect(&key, &k, index.pos)?;
                    return Ok(TExpr { kind: TExprKind::MapGet(Box::new(b), Box::new(key), e.pos.line), ty: *v });
                }
                if b.ty == Ty::Bajtok {
                    let i = self.value_expect(index, Some(&Ty::Int))?;
                    expect(&i, &Ty::Int, index.pos)?;
                    let line = TExpr { kind: TExprKind::Int(e.pos.line as i64), ty: Ty::Int };
                    let kind = TExprKind::RtCall { func: "bajtok_at", args: vec![b, i, line], bits: 0 };
                    return Ok(TExpr { kind, ty: u8_ty() });
                }
                if b.ty == Ty::Str {
                    // string indexelése: az i-edik karakter (UTF-8 helyesen)
                    let i = self.value_expect(index, Some(&Ty::Int))?;
                    expect(&i, &Ty::Int, index.pos)?;
                    let line = TExpr { kind: TExprKind::Int(e.pos.line as i64), ty: Ty::Int };
                    let kind = TExprKind::RtCall { func: "str_at", args: vec![b, i, line], bits: 0 };
                    return Ok(TExpr { kind, ty: Ty::Str });
                }
                let Ty::List(elem) = b.ty.clone() else {
                    return Err(CompileError::new(e.pos, format!("'{}' nem indexelhető", b.ty.name())));
                };
                let i = self.value_expect(index, Some(&Ty::Int))?;
                expect(&i, &Ty::Int, index.pos)?;
                (TExprKind::Index(Box::new(b), Box::new(i), e.pos.line), *elem)
            }
            ExprKind::Tuple(items) => {
                let vart = match expected {
                    Some(Ty::Tuple(xs)) if xs.len() == items.len() => Some(xs.clone()),
                    Some(Ty::Fallible(inner, _)) => match inner.as_ref() {
                        Ty::Tuple(xs) if xs.len() == items.len() => Some(xs.clone()),
                        _ => None,
                    },
                    _ => None,
                };
                let mut tagok = Vec::new();
                for (i, it) in items.iter().enumerate() {
                    let v = self.value_expect(it, vart.as_ref().map(|xs| &xs[i]))?;
                    tagok.push(v);
                }
                let ty = Ty::Tuple(tagok.iter().map(|t| t.ty.clone()).collect());
                (TExprKind::Tuple(tagok), ty)
            }
            ExprKind::List(items) => {
                let expected_elem = match expected {
                    Some(Ty::List(elem)) => Some(elem.as_ref().clone()),
                    _ => None,
                };
                let mut titems = Vec::new();
                let mut elem_ty = expected_elem.clone();
                for item in items {
                    let v = self.value_expect(item, elem_ty.as_ref())?;
                    match &elem_ty {
                        Some(t) => expect(&v, t, item.pos)?,
                        None => elem_ty = Some(v.ty.clone()),
                    }
                    titems.push(v);
                }
                let Some(elem) = elem_ty else {
                    return Err(CompileError::new(
                        e.pos,
                        "az üres lista elemtípusa nem kikövetkeztethető; írd ki, pl. xs: [int] = []",
                    ));
                };
                (TExprKind::List(titems), Ty::List(Box::new(elem)))
            }
            ExprKind::Map(entries) => {
                let (mut kt, mut vt) = match expected {
                    Some(Ty::Map(k, v)) => (Some(k.as_ref().clone()), Some(v.as_ref().clone())),
                    _ => (None, None),
                };
                let mut tentries = Vec::new();
                for (k, v) in entries {
                    let kv = self.value_expect(k, kt.as_ref())?;
                    match &kt {
                        Some(t) => expect(&kv, t, k.pos)?,
                        None => {
                            if !matches!(kv.ty, Ty::Int | Ty::Str | Ty::Bool | Ty::Fixed(_) | Ty::Atom) {
                                return Err(CompileError::new(
                                    k.pos,
                                    format!("a szótár kulcsa egész szám, string, bool vagy atom lehet, nem '{}'", kv.ty.name()),
                                ));
                            }
                            kt = Some(kv.ty.clone());
                        }
                    }
                    let vv = self.value_expect(v, vt.as_ref())?;
                    match &vt {
                        Some(t) => expect(&vv, t, v.pos)?,
                        None => vt = Some(vv.ty.clone()),
                    }
                    tentries.push((kv, vv));
                }
                let (Some(k), Some(v)) = (kt, vt) else {
                    return Err(CompileError::new(
                        e.pos,
                        "az üres szótár típusa nem kikövetkeztethető; írd ki, pl. m: {string: int} = {}",
                    ));
                };
                (TExprKind::Map(tentries), Ty::Map(Box::new(k), Box::new(v)))
            }
            ExprKind::Unary(op, inner) => {
                let szam = if *op == UnOp::Neg { vart_szam(expected) } else { None };
                // negatív literál a várt fix típusban: -128 egy i8
                if let (Some(Ty::Fixed(f)), ExprKind::Int(n)) = (&szam, &inner.kind) {
                    let ertek = -literal_ertek(*n);
                    if !f.fits(ertek) {
                        return Err(tartomany_hiba(e.pos, ertek, *f));
                    }
                    return Ok(TExpr { kind: TExprKind::Int(f.tarolt(ertek)), ty: Ty::Fixed(*f) });
                }
                let v = self.value_expect(inner, szam.as_ref())?;
                if let (UnOp::Neg, Ty::Fixed(f)) = (op, &v.ty) {
                    if !f.signed {
                        return Err(CompileError::new(
                            e.pos,
                            format!("előjel nélküli típus ('{}') nem negálható", f.name()),
                        ));
                    }
                    // -x = 0 - x, a túlcsordulás-ellenőrzéssel együtt (-(-128) nem fér el i8-ban)
                    let nulla = TExpr { kind: TExprKind::Int(0), ty: v.ty.clone() };
                    let ty = v.ty.clone();
                    return Ok(TExpr { kind: TExprKind::Binary(BinOp::Sub, Box::new(nulla), Box::new(v), e.pos.line), ty });
                }
                let ok = match op {
                    UnOp::Neg => matches!(v.ty, Ty::Int | Ty::Float | Ty::F32),
                    UnOp::Not => v.ty == Ty::Bool,
                };
                if !ok {
                    let sym = if *op == UnOp::Neg { "-" } else { "not" };
                    return Err(CompileError::new(
                        e.pos,
                        format!("a(z) '{}' nem alkalmazható '{}' típusra", sym, v.ty.name()),
                    ));
                }
                let ty = v.ty.clone();
                (TExprKind::Unary(*op, Box::new(v)), ty)
            }
            ExprKind::Binary(op, l, r) => {
                let aritmetikai = matches!(
                    op,
                    BinOp::Add | BinOp::Sub | BinOp::Mul | BinOp::Div | BinOp::Mod | BinOp::WrapAdd | BinOp::WrapSub | BinOp::WrapMul
                );
                let vart = if aritmetikai { vart_szam(expected) } else { None };
                let (lv, rv) = if szam_literal(l) && !szam_literal(r) {
                    // `1 + x`: a literál az x típusát kapja (x: u8 → 1 is u8)
                    let rv = self.value_expect(r, vart.as_ref())?;
                    let lv = self.value_expect(l, Some(&rv.ty))?;
                    (lv, rv)
                } else {
                    let lv = self.value_expect(l, vart.as_ref())?;
                    let rv = self.value_expect(r, Some(&lv.ty))?;
                    (lv, rv)
                };
                let ty = binary_type(*op, &lv.ty, &rv.ty).ok_or_else(|| {
                    let hint = if matches!((&lv.ty, &rv.ty), (Ty::Int, Ty::Float) | (Ty::Float, Ty::Int)) {
                        " – int és float nem keverhető, használd a float(...) vagy int(...) átváltást"
                    } else if lv.ty != rv.ty && szamtipus(&lv.ty) && szamtipus(&rv.ty) {
                        " – különböző számtípusok nem keverhetők; átváltás kiírva: u8(x), int(x), f32(x) …"
                    } else if matches!(op, BinOp::WrapAdd | BinOp::WrapSub | BinOp::WrapMul) {
                        " – a körbeforduló művelet egész típusokra való (int, u8 … u64, i8 … i32)"
                    } else if matches!((&lv.ty, &rv.ty), (Ty::Str, _) | (_, Ty::Str)) {
                        " – szöveggé alakítás: string(x)"
                    } else {
                        ""
                    };
                    CompileError::new(
                        e.pos,
                        format!(
                            "a(z) '{}' nem alkalmazható '{}' és '{}' típusra{}",
                            op_symbol(*op),
                            lv.ty.name(),
                            rv.ty.name(),
                            hint
                        ),
                    )
                })?;
                (TExprKind::Binary(*op, Box::new(lv), Box::new(rv), e.pos.line), ty)
            }
            ExprKind::Call { callee, args } => return self.call(callee, args, e.pos, expected),
            ExprKind::Try(inner) => {
                let v = self.value_expect(inner, None)?;
                let Ty::Fallible(result, hiba_ty) = v.ty.clone() else {
                    return Err(CompileError::new(
                        inner.pos,
                        format!("a try hibát adható (T!) értéket vár, de ez '{}'", v.ty.name()),
                    ));
                };
                let in_main = match &self.ret {
                    Some(Ty::Fallible(_, sajat)) => {
                        if sajat != &hiba_ty {
                            return Err(CompileError::new(
                                e.pos,
                                format!(
                                    "a try nem adhat tovább '{}' hibát egy '{}' hibát adó függvényből; alakítsd át: … else e => return hiba(…)",
                                    hiba_ty.name(),
                                    sajat.name()
                                ),
                            ));
                        }
                        false
                    }
                    _ if self.is_main => true,
                    _ => {
                        return Err(CompileError::new(
                            e.pos,
                            "a try csak T! visszatérési típusú függvényben (vagy a main-ben) használható; helyben: ... else e => ...",
                        ))
                    }
                };
                (TExprKind::Try { inner: Box::new(v), in_main, line: e.pos.line }, *result)
            }
            ExprKind::Else { value, err, handler } => return self.else_expr(value, err.as_ref(), handler, e.pos, false),
            ExprKind::Lambda { params, body, is_async } => return self.lambda(params, body, *is_async, expected, e.pos),
            ExprKind::Await(inner) => {
                if !self.can_await {
                    return Err(CompileError::new(
                        e.pos,
                        "await csak 'async fn' függvényben és a main-ben használható (lambdában nem)",
                    ));
                }
                let v = self.value_expect(inner, None)?;
                let Ty::Task(result) = v.ty.clone() else {
                    return Err(CompileError::new(
                        inner.pos,
                        format!("await feladatot (Task) vár, de ez '{}'", v.ty.name()),
                    ));
                };
                (TExprKind::Await(Box::new(v)), *result)
            }
        };
        Ok(TExpr { kind, ty })
    }

    /// `kif else e => kezelo`: a hiba helyben kezelése.
    /// `discard`: utasításként áll, a sikeres érték eldobódik.
    fn else_expr(
        &mut self,
        value: &Expr,
        err: Option<&(String, Pos)>,
        handler: &LambdaBody,
        pos: Pos,
        discard: bool,
    ) -> Result<TExpr> {
        let v = self.value_expect(value, None)?;
        let Ty::Fallible(result, hiba_ty) = v.ty.clone() else {
            return Err(CompileError::new(
                value.pos,
                format!("az else hibát adható (T!) értéket vár, de ez '{}'", v.ty.name()),
            ));
        };
        let result = if discard { Ty::Void } else { *result };
        self.scopes.push(HashMap::new());
        let checked = (|| -> Result<(Option<LocalId>, ElseHandler)> {
            let err_local = match err {
                Some((name, p)) => Some(self.declare(name, (*hiba_ty).clone(), *p)?),
                None => None,
            };
            let handler = match handler {
                LambdaBody::Expr(h) => {
                    if result == Ty::Void {
                        ElseHandler::Expr(Box::new(self.expr(h, None)?))
                    } else {
                        let hv = self.value_expect(h, Some(&result))?;
                        expect(&hv, &result, h.pos)?;
                        ElseHandler::Expr(Box::new(hv))
                    }
                }
                LambdaBody::Block(stmts) => {
                    if result == Ty::Void || diverges(stmts) {
                        ElseHandler::Block(self.block(stmts)?, None)
                    } else if let Some(Stmt { kind: StmtKind::Expr(last), .. }) = stmts.last() {
                        // az utolsó sor a tartalékérték
                        self.scopes.push(HashMap::new());
                        let checked = (|| -> Result<(Vec<TStmt>, TExpr)> {
                            let body = stmts[..stmts.len() - 1]
                                .iter()
                                .map(|s| self.statement(s))
                                .collect::<Result<Vec<_>>>()?;
                            let v = self.value_expect(last, Some(&result))?;
                            expect(&v, &result, last.pos)?;
                            Ok((body, v))
                        })();
                        self.scopes.pop();
                        let (body, v) = checked?;
                        ElseHandler::Block(body, Some(Box::new(v)))
                    } else {
                        return Err(CompileError::new(
                            pos,
                            "az else-blokk utolsó sora legyen a tartalékérték, vagy végződjön return / break / continue utasítással",
                        ));
                    }
                }
            };
            Ok((err_local, handler))
        })();
        self.scopes.pop();
        let (err_local, handler) = checked?;
        Ok(TExpr { kind: TExprKind::Else { value: Box::new(v), err_local, handler }, ty: result })
    }

    /// Lambda ellenőrzése külön függvényként; a használt külső változókat elkapja.
    fn lambda(&mut self, params: &[LambdaParam], body: &LambdaBody, is_async: bool, expected: Option<&Ty>, pos: Pos) -> Result<TExpr> {
        if self.const_ctx {
            return Err(CompileError::new(pos, "konstans kifejezésben lambda nem állhat"));
        }
        let (exp_params, exp_ret) = match expected {
            Some(Ty::Fn(p, r)) => (Some(p.clone()), Some(r.as_ref().clone())),
            _ => (None, None),
        };
        if let Some(ep) = &exp_params {
            if ep.len() != params.len() {
                return Err(CompileError::new(
                    pos,
                    format!("a lambdának {} paramétere van, de itt {} paraméterű függvény kell", params.len(), ep.len()),
                ));
            }
        }

        // a külső függvényben látható változók elkaphatók
        let mut outer = self.outer.clone();
        for scope in &self.scopes {
            for (name, id) in scope {
                outer.insert(name.clone(), self.locals[*id].ty.clone());
            }
        }
        let symbol = format!("{}.lambda{}", self.symbol, self.lambdas.len());
        // async lambdánál a várt visszatérési típus Task[T]: a törzs T-t ad vissza
        let exp_ret = match (is_async, exp_ret) {
            (true, Some(Ty::Task(t))) => Some(*t),
            (true, _) => None,
            (false, r) => r,
        };
        let ret = exp_ret.filter(|r| *r != Ty::Unknown);
        let mut child = FnChecker::new(self.program, self.module, self.imports, symbol.clone(), ret, false);
        child.outer = outer;
        child.can_await = is_async;
        child.tp = self.tp.clone();

        let mut param_ids = Vec::new();
        let mut param_tys = Vec::new();
        for (i, p) in params.iter().enumerate() {
            let ty = match (&p.ty, exp_params.as_ref().map(|e| &e[i])) {
                (Some(t), exp) => {
                    let t = self.program.resolve_type_p(self.module, self.imports, t, &self.tp)?;
                    if let Some(e) = exp.filter(|e| **e != Ty::Unknown) {
                        if *e != t {
                            return Err(CompileError::new(
                                p.pos,
                                format!("a(z) '{}' paraméter típusa itt '{}' kell legyen", p.name, e.name()),
                            ));
                        }
                    }
                    t
                }
                (None, Some(e)) if *e != Ty::Unknown => e.clone(),
                _ => {
                    return Err(CompileError::new(
                        p.pos,
                        format!("a(z) '{}' paraméter típusa nem kikövetkeztethető; írd ki: ({}: típus) => ...", p.name, p.name),
                    ))
                }
            };
            param_ids.push(child.declare(&p.name, ty.clone(), p.pos)?);
            param_tys.push(ty);
        }

        let body = match body {
            LambdaBody::Expr(e) => {
                match child.ret.clone() {
                    // nincs visszatérési érték: a kifejezés értéke eldobódik
                    Some(Ty::Void) => vec![TStmt::Expr(child.expr(e, None)?)],
                    Some(r) => {
                        child.top_level = true;
                        let v = child.value_expect(e, Some(&r))?;
                        expect(&v, &r, e.pos)?;
                        vec![TStmt::Return(Some(v))]
                    }
                    None => {
                        let v = child.expr(e, None)?;
                        child.ret = Some(v.ty.clone());
                        if v.ty == Ty::Void {
                            vec![TStmt::Expr(v)]
                        } else {
                            vec![TStmt::Return(Some(v))]
                        }
                    }
                }
            }
            LambdaBody::Block(stmts) => {
                let mut b = child.block(stmts)?;
                let fallible_void = matches!(child.ret_ty(), Ty::Fallible(v, _) if *v == Ty::Void);
                if child.ret_ty() != Ty::Void && !fallible_void && !always_returns(stmts) {
                    return Err(CompileError::new(pos, "a lambda nem minden ágon ad vissza értéket"));
                }
                if fallible_void {
                    b.push(ok_return(child.ret_ty()));
                }
                b
            }
        };
        let ret = child.ret_ty();

        // az elkapott változók értéke a külső függvényben (szükség esetén ott is elkapva)
        let mut captures = Vec::new();
        for (name, _) in &child.captures {
            let id = self.resolve_var(name).expect("az elkapott változónak láthatónak kell lennie");
            captures.push(TExpr { kind: TExprKind::Local(id), ty: self.locals[id].ty.clone() });
        }
        let env: Vec<LocalId> = child.captures.iter().map(|(_, id)| *id).collect();
        if is_async {
            // a törzs egy belső async függvény (paraméterei: az elkapott értékek és a lambda
            // paraméterei); a closure ezt indítja el, és a feladatot adja vissza
            let belso = format!("{}.async", symbol);
            let mut kep = std::mem::take(&mut child.kep);
            kep.felvesz(Kepesseg::Async, pos);
            self.program.kepessegek.borrow_mut().insert(belso.clone(), kep);
            self.lambdas.extend(child.lambdas);
            let mut belso_params = env.clone();
            belso_params.extend(&param_ids);
            let mut locals = Vec::new();
            let mut args = Vec::new();
            for &id in &belso_params {
                let l = child.locals[id].clone();
                args.push(TExpr { kind: TExprKind::Local(locals.len()), ty: l.ty.clone() });
                locals.push(l);
            }
            let kulso_env: Vec<LocalId> = (0..env.len()).collect();
            let kulso_params: Vec<LocalId> = (env.len()..locals.len()).collect();
            self.lambdas.push(TFunction {
                symbol: belso.clone(),
                is_main: false,
                params: belso_params,
                locals: child.locals,
                ret: ret.clone(),
                body,
                is_async: true,
                env: None,
                bpf: None,
                csak_bpf: false,
            });
            let task_ty = Ty::Task(Box::new(ret));
            let inditas = TExpr { kind: TExprKind::Spawn { func: belso, args, vedett: None, halasztott: false }, ty: task_ty.clone() };
            let mut kulso_kep = FnKep::uj(self.module);
            kulso_kep.felvesz(Kepesseg::Async, pos);
            self.program.kepessegek.borrow_mut().insert(symbol.clone(), kulso_kep);
            self.lambdas.push(TFunction {
                symbol: symbol.clone(),
                is_main: false,
                params: kulso_params,
                locals,
                ret: task_ty.clone(),
                body: vec![TStmt::Return(Some(inditas))],
                is_async: false,
                env: Some(kulso_env),
                bpf: None,
                csak_bpf: false,
            });
            let mut captures = Vec::new();
            for (name, _) in &child.captures {
                let id = self.resolve_var(name).expect("az elkapott változónak láthatónak kell lennie");
                captures.push(TExpr { kind: TExprKind::Local(id), ty: self.locals[id].ty.clone() });
            }
            return Ok(TExpr { kind: TExprKind::Closure { func: symbol, captures }, ty: Ty::Fn(param_tys, Box::new(task_ty)) });
        }
        self.program.kepessegek.borrow_mut().insert(symbol.clone(), std::mem::take(&mut child.kep));
        self.lambdas.extend(child.lambdas);
        self.lambdas.push(TFunction {
            symbol: symbol.clone(),
            is_main: false,
            params: param_ids,
            locals: child.locals,
            ret: ret.clone(),
            body,
            is_async: false,
            env: Some(env),
            bpf: None,
            csak_bpf: false,
        });
        Ok(TExpr { kind: TExprKind::Closure { func: symbol, captures }, ty: Ty::Fn(param_tys, Box::new(ret)) })
    }

    /// `async(f, a, b)` / `async(:halasztott, f, a)` (3.5, `std::async`): bármely függvény (sima,
    /// async, lambda, függvényérték) feladatként. Belső async burkoló készül – paraméterei a
    /// függvényérték és az argumentumok, törzse `return f(args)` (async függvénynél `return await
    /// f(args)`) –, és ez indul el; az eredmény `Task[T]`.
    fn async_inditas(&mut self, halasztott: bool, func: &Expr, args: &[Expr], pos: Pos) -> Result<TExpr> {
        // előbb az argumentumok (a lambda paramétereinek típusa ezekből adódik)
        let mut targs = Vec::new();
        for a in args {
            self.top_level = false;
            targs.push(self.value_expect(a, None)?);
        }
        let vart = Ty::Fn(targs.iter().map(|a| a.ty.clone()).collect(), Box::new(Ty::Unknown));
        self.top_level = false;
        let fv = self.value_expect(func, Some(&vart))?;
        let Ty::Fn(params, ret) = fv.ty.clone() else {
            return Err(CompileError::new(
                func.pos,
                format!("az async(…) első argumentuma (az indítási mód után) függvény kell legyen, nem '{}'", fv.ty.name()),
            ));
        };
        if params.len() != targs.len() {
            return Err(CompileError::new(
                pos,
                format!("a függvény {} argumentumot vár, de az async(…) {} argumentumot ad át", params.len(), targs.len()),
            ));
        }
        for ((a, p), e) in targs.iter().zip(&params).zip(args) {
            expect(a, p, e.pos)?;
        }
        // async függvény (értékként: Task-ot adó closure): a burkoló megvárja
        let (eredmeny, async_fv) = match *ret {
            Ty::Task(t) => (*t, true),
            t => (t, false),
        };
        let belso = format!("{}.inditas{}", self.symbol, self.lambdas.len());
        let mut locals = vec![Local { name: "#f".into(), ty: fv.ty.clone() }];
        for (i, p) in params.iter().enumerate() {
            locals.push(Local { name: format!("#a{}", i), ty: p.clone() });
        }
        let hivas = TExpr {
            kind: TExprKind::CallValue {
                callee: Box::new(TExpr { kind: TExprKind::Local(0), ty: fv.ty.clone() }),
                args: (1..locals.len()).map(|i| TExpr { kind: TExprKind::Local(i), ty: locals[i].ty.clone() }).collect(),
            },
            ty: if async_fv { Ty::Task(Box::new(eredmeny.clone())) } else { eredmeny.clone() },
        };
        let hivas = if async_fv { TExpr { kind: TExprKind::Await(Box::new(hivas)), ty: eredmeny.clone() } } else { hivas };
        let body = if eredmeny == Ty::Void { vec![TStmt::Expr(hivas)] } else { vec![TStmt::Return(Some(hivas))] };
        let mut kep = FnKep::uj(self.module);
        kep.felvesz(Kepesseg::Async, pos);
        kep.felvesz(Kepesseg::FuggvenyErtek, pos);
        self.program.kepessegek.borrow_mut().insert(belso.clone(), kep);
        self.lambdas.push(TFunction {
            symbol: belso.clone(),
            is_main: false,
            params: (0..locals.len()).collect(),
            locals,
            ret: eredmeny.clone(),
            body,
            is_async: true,
            env: None,
            bpf: None,
            csak_bpf: false,
        });
        let mut spawn_args = vec![fv];
        spawn_args.extend(targs);
        Ok(TExpr {
            kind: TExprKind::Spawn { func: belso, args: spawn_args, vedett: None, halasztott },
            ty: Ty::Task(Box::new(eredmeny)),
        })
    }

    /// Modulszintű név értékként; az async függvényből indító closure lesz (a hívása Task-ot ad).
    fn ertek_szimbolumbol(&mut self, sym: Option<&'a Symbol>, full: &str, pos: Pos) -> Result<TExpr> {
        let Some(Symbol::Function(f)) = sym else { return self.symbol_value(sym, full, pos) };
        if !f.is_async || f.kulso.is_some() || f.bpf.is_some() || f.is_entry_main {
            return self.symbol_value(sym, full, pos);
        }
        let symbol = format!("{}.lambda{}", self.symbol, self.lambdas.len());
        let locals: Vec<Local> = f.params.iter().enumerate().map(|(i, t)| Local { name: format!("#p{}", i), ty: t.clone() }).collect();
        let args = locals.iter().enumerate().map(|(i, l)| TExpr { kind: TExprKind::Local(i), ty: l.ty.clone() }).collect();
        let task_ty = Ty::Task(Box::new(f.ret.clone()));
        let inditas = TExpr { kind: TExprKind::Spawn { func: f.symbol.clone(), args, vedett: None, halasztott: false }, ty: task_ty.clone() };
        let mut kep = FnKep::uj(self.module);
        kep.felvesz(Kepesseg::Async, pos);
        self.program.kepessegek.borrow_mut().insert(symbol.clone(), kep);
        self.lambdas.push(TFunction {
            symbol: symbol.clone(),
            is_main: false,
            params: (0..locals.len()).collect(),
            locals,
            ret: task_ty.clone(),
            body: vec![TStmt::Return(Some(inditas))],
            is_async: false,
            env: Some(Vec::new()),
            bpf: None,
            csak_bpf: false,
        });
        Ok(TExpr { kind: TExprKind::Closure { func: symbol, captures: Vec::new() }, ty: Ty::Fn(f.params.clone(), Box::new(task_ty)) })
    }

    /// Modulszintű név értékként: konstans vagy modulváltozó.
    fn symbol_value(&self, sym: Option<&Symbol>, full: &str, pos: Pos) -> Result<TExpr> {
        match sym {
            Some(Symbol::Enum { .. }) => Err(CompileError::new(
                pos,
                format!("a(z) '{}' felsorolt típus; egy változata: {}.Valtozat", full, full),
            )),
            Some(Symbol::Const { value, .. }) => Ok(value.to_expr()),
            Some(Symbol::Global { id, .. }) if self.program.bpf_map_of.contains_key(id) => {
                Err(CompileError::new(pos, bpf_map_hiba(full)))
            }
            Some(Symbol::Global { id, ty }) => {
                if self.const_ctx {
                    return Err(CompileError::new(
                        pos,
                        format!("a(z) '{}' modulváltozó, nem használható konstans kifejezésben", full),
                    ));
                }
                Ok(TExpr { kind: TExprKind::Global(*id), ty: ty.clone() })
            }
            Some(Symbol::Function(f)) => {
                if f.is_entry_main {
                    return Err(CompileError::new(pos, "a 'main' függvény nem használható értékként"));
                }
                if f.kulso.is_some() {
                    return Err(CompileError::new(
                        pos,
                        format!("extern függvény nem használható értékként; csomagold lambdába, pl. x => {}(x)", full),
                    ));
                }
                if f.bpf.is_some() {
                    return Err(CompileError::new(
                        pos,
                        format!("a(z) '{}' BPF-program: értékként csak a bpf.betolt({}, …) kaphatja meg", full, full),
                    ));
                }
                if f.is_async {
                    return Err(CompileError::new(
                        pos,
                        format!("async függvény még nem használható értékként; csomagold lambdába, pl. x => {}(x)", full),
                    ));
                }
                let ty = Ty::Fn(f.params.clone(), Box::new(f.ret.clone()));
                Ok(TExpr { kind: TExprKind::FnRef(f.symbol.clone()), ty })
            }
            Some(Symbol::Record { .. }) | Some(Symbol::GenRecord { .. }) => Err(CompileError::new(
                pos,
                format!("a(z) '{}' rekordtípus; létrehozás: {}(mezo: ...)", full, full),
            )),
            Some(Symbol::GenFn { .. }) => Err(CompileError::new(
                pos,
                format!("a(z) '{}' generikus függvény: értékként egy lambdába csomagolva adható át, pl. x => {}(x)", full, full),
            )),
            None => {
                let hint = if self.const_ctx { " (konstans csak a definíciója után használható)" } else { "" };
                Err(CompileError::new(pos, format!("ismeretlen név: '{}'{}", full, hint)))
            }
        }
    }

    /// A hívott kifejezés feloldása. Visszaadja a célpontot és a megjelenítendő nevet.
    fn callee(&mut self, callee: &Expr, pos: Pos) -> Result<(Callee<'a>, String)> {
        let from_symbol = |sym: Option<&'a Symbol>, full: String| -> Result<(Callee<'a>, String)> {
            match sym {
                Some(Symbol::Function(f)) => Ok((Callee::Function(f, None), full)),
                Some(Symbol::Record { id, .. }) => Ok((Callee::Record(*id), full)),
                Some(Symbol::GenFn { idx, .. }) => Ok((Callee::GenFn(*idx, None, None), full)),
                Some(Symbol::GenRecord { idx, .. }) => Ok((Callee::GenRecord(*idx, None), full)),
                // függvény típusú konstans vagy modulváltozó
                Some(Symbol::Const { value, .. }) if matches!(value.ty(), Ty::Fn(..)) => {
                    Ok((Callee::Value(value.to_expr()), full))
                }
                Some(Symbol::Global { id, ty }) if matches!(ty, Ty::Fn(..)) => {
                    Ok((Callee::Value(TExpr { kind: TExprKind::Global(*id), ty: ty.clone() }), full))
                }
                Some(_) => Err(CompileError::new(pos, format!("a(z) '{}' nem függvény", full))),
                None => Err(CompileError::new(pos, format!("ismeretlen függvény: '{}'", full))),
            }
        };
        // `f[int](x)` / `Par[int](…)`: generikus sablon kiírt típusargumentummal
        if let ExprKind::Index(base, tipus) = &callee.kind {
            let sym = match &base.kind {
                ExprKind::Name(n) if !self.is_variable(n) => self.module_symbol(n),
                ExprKind::Field(b, n) => match self.module_alias(b) {
                    Some(m) => self.qualified(m, n, base.pos)?,
                    None => None,
                },
                _ => None,
            };
            if let Some(Symbol::GenFn { idx, .. } | Symbol::GenRecord { idx, .. }) = sym {
                let te = kifejezes_tipusa(tipus)
                    .ok_or_else(|| CompileError::new(tipus.pos, "a szögletes zárójelben egy típusnév álljon, pl. f[int](x)"))?;
                let t = self.program.resolve_type_p(self.module, self.imports, &te, &self.tp)?;
                return Ok(match sym {
                    Some(Symbol::GenFn { .. }) => (Callee::GenFn(*idx, None, Some(t)), "generikus függvény".into()),
                    _ => (Callee::GenRecord(*idx, Some(vec![t])), "generikus rekord".into()),
                });
            }
        }
        // `csatorna[T](n)`: a szögletes zárójelben az elemtípus
        if let ExprKind::Index(base, tipus) = &callee.kind {
            if matches!(&base.kind, ExprKind::Name(n) if n == "csatorna" && !self.is_variable(n) && self.module_symbol(n).is_none()) {
                let te = kifejezes_tipusa(tipus).ok_or_else(|| {
                    CompileError::new(tipus.pos, "a csatorna elemtípusa egy típusnév, pl. csatorna[int](16)")
                })?;
                let t = self.program.resolve_type_p(self.module, self.imports, &te, &self.tp)?;
                return Ok((Callee::Csatorna(Some(t)), "csatorna".into()));
            }
        }
        match &callee.kind {
            ExprKind::Name(name) => {
                if self.is_variable(name) {
                    let v = self.value_expect(callee, None)?;
                    if !matches!(v.ty, Ty::Fn(..)) {
                        return Err(CompileError::new(pos, format!("a(z) '{}' változó, nem függvény ('{}')", name, v.ty.name())));
                    }
                    return Ok((Callee::Value(v), name.clone()));
                }
                if let Some(t) = Ty::from_name(name) {
                    return Ok((Callee::Cast(t), name.clone()));
                }
                if name == "len" {
                    return Ok((Callee::Len(None), name.clone()));
                }
                if let Some(Target::Builtin(m)) = self.imports.names.get(name) {
                    return Ok((Callee::Builtin(m, name.clone()), name.clone()));
                }
                if name == "csatorna" && self.module_symbol(name).is_none() {
                    return Ok((Callee::Csatorna(None), name.clone()));
                }
                // `bajtok(...)`: a bájtsor létrehozása, ha nincs ilyen nevű függvény a modulban
                if name == "bajtok" && self.module_symbol(name).is_none() {
                    return Ok((Callee::Cast(Ty::Bajtok), name.clone()));
                }
                // `atom(...)` (3.5): ugyanígy környezetfüggő
                if name == "atom" && self.module_symbol(name).is_none() {
                    return Ok((Callee::Cast(Ty::Atom), name.clone()));
                }
                from_symbol(self.module_symbol(name), name.clone())
            }
            ExprKind::Field(base, name) => {
                if let Some(eid) = self.enum_of(base) {
                    return Ok((Callee::Valtozat(eid, name.clone()), format!("{}.{}", self.program.enums[eid].name, name)));
                }
                if let Some(rid) = self.packed_of(base) {
                    return Ok((Callee::Packed(rid, name.clone()), format!("{}.{}", self.program.records.borrow()[rid].name, name)));
                }
                if let Some(m) = self.module_alias(base) {
                    let full = format!("{}.{}", m, name);
                    return match self.qualified(m, name, pos)? {
                        None => match self.imports.aliases.get(m) {
                            Some(Target::Builtin(bm)) if builtin_exists(bm, name) => {
                                Ok((Callee::Builtin(bm, name.clone()), full))
                            }
                            _ => Err(CompileError::new(pos, format!("ismeretlen függvény: '{}'", full))),
                        },
                        some => from_symbol(some, full),
                    };
                }
                self.method(base, name, pos)
            }
            _ => {
                let v = self.value_expect(callee, None)?;
                if !matches!(v.ty, Ty::Fn(..)) {
                    return Err(CompileError::new(pos, format!("'{}' típusú érték nem hívható", v.ty.name())));
                }
                Ok((Callee::Value(v), "függvényérték".into()))
            }
        }
    }

    /// Pont-szintaxisú hívás: `fogado.nev(...)`.
    fn method(&mut self, recv: &Expr, name: &str, pos: Pos) -> Result<(Callee<'a>, String)> {
        if let Some((idx, k, _)) = self.bpf_map(recv) {
            return Ok((Callee::BpfMap(idx, name.to_string(), k), name.to_string()));
        }
        match name {
            "push" | "pop" | "hozzafuz" => {
                let (place, ty) = self.place(recv).map_err(|_| {
                    CompileError::new(pos, format!("a(z) '{}' csak változóban vagy mezőben tárolt listán hívható", name))
                })?;
                if ty == Ty::Bajtok {
                    let op = match name {
                        "push" => ListMut::BajtPush,
                        "pop" => ListMut::BajtPop,
                        _ => ListMut::BajtHozzafuz,
                    };
                    return Ok((Callee::ListMut(op, place, u8_ty()), name.to_string()));
                }
                if name == "hozzafuz" {
                    return Err(CompileError::new(pos, format!("a(z) 'hozzafuz' bájtsoron hívható, ez '{}'", ty.name())));
                }
                let Ty::List(elem) = ty else {
                    return Err(CompileError::new(pos, format!("a(z) '{}' csak listán hívható, ez '{}'", name, ty.name())));
                };
                let callee = if name == "push" { Callee::Push(place, *elem) } else { Callee::Pop(place, *elem) };
                return Ok((callee, name.to_string()));
            }
            "torol" | "beszur" => {
                let (place, ty) = self.place(recv).map_err(|_| {
                    CompileError::new(pos, format!("a(z) '{}' csak változóban vagy mezőben tárolt listán hívható", name))
                })?;
                if let (Ty::Map(k, _), "torol") = (&ty, name) {
                    return Ok((Callee::ListMut(ListMut::MapTorol, place, *k.clone()), name.to_string()));
                }
                let Ty::List(elem) = ty else {
                    return Err(CompileError::new(pos, format!("a(z) '{}' csak listán hívható, ez '{}'", name, ty.name())));
                };
                let op = if name == "torol" { ListMut::Torol } else { ListMut::Beszur };
                return Ok((Callee::ListMut(op, place, *elem), name.to_string()));
            }
            "len" => {
                let v = self.value_expect(recv, None)?;
                return Ok((Callee::Len(Some(v)), name.to_string()));
            }
            _ => {}
        }
        let v = self.value_expect(recv, None)?;
        if let Ty::BpfKorny(k) = v.ty {
            return bpf_metodus(k, v, name, pos);
        }
        if v.ty == Ty::BpfUt {
            let op = match name {
                "vegzodik" => BpfOp::UtVegzodik,
                "kezdodik" => BpfOp::UtKezdodik,
                _ => return Err(CompileError::new(pos, format!("a(z) 'bpf.Ut' típusnak nincs '{}' metódusa (van: vegzodik, kezdodik)", name))),
            };
            return Ok((Callee::BpfUt(op, v), name.to_string()));
        }
        // C++-szerű feladatkezelés (3.5, std::future): get / wait / wait_for / kesz
        if let Ty::Task(eredmeny) = v.ty.clone() {
            let (func, params, ret) = match name {
                "get" => {
                    self.get_hely.get_or_insert(pos);
                    return Ok((Callee::TaskGet(v, *eredmeny), name.to_string()));
                }
                "wait" => {
                    self.get_hely.get_or_insert(pos);
                    ("task_var", vec![], Ty::Void)
                }
                "wait_for" => {
                    self.get_hely.get_or_insert(pos);
                    ("task_var_ig", vec![Ty::Int], Ty::Bool)
                }
                "kesz" => ("task_kesz", vec![], Ty::Bool),
                _ => {
                    return Err(CompileError::new(
                        pos,
                        format!("a feladatnak (Task) nincs '{}' metódusa (van: get, wait, wait_for, kesz)", name),
                    ))
                }
            };
            return Ok((Callee::Rt { func, recv: v, params, ret, bits: 0, sor: false }, name.to_string()));
        }
        if let Ty::Csatorna(elem) = v.ty.clone() {
            let elem = *elem;
            let (func, params, ret, bits, sor) = match name {
                "kuld" => ("csatorna_kuld", vec![elem.clone()], Ty::Task(Box::new(Ty::Void)), 0b10, true),
                "fogad" => ("csatorna_fogad", vec![], Ty::Task(Box::new(Ty::hibas(elem.clone()))), 0, false),
                "lezar" => ("csatorna_lezar", vec![], Ty::Void, 0, false),
                "hossz" => ("csatorna_hossz", vec![], Ty::Int, 0, false),
                _ => {
                    return Err(CompileError::new(
                        pos,
                        format!("a csatornának nincs '{}' metódusa (van: kuld, fogad, lezar, hossz)", name),
                    ))
                }
            };
            return Ok((Callee::Rt { func, recv: v, params, ret, bits, sor }, name.to_string()));
        }
        // beépített string- és listametódusok
        if v.ty == Ty::Str {
            if let Some((func, params, ret)) = str_method(name) {
                return Ok((Callee::Rt { func, recv: v, params, ret, bits: 0, sor: false }, name.to_string()));
            }
        }
        if let Ty::Map(k, val) = &v.ty {
            let (k, val) = (k.as_ref().clone(), val.as_ref().clone());
            let m = match name {
                "van" => Some(("map_has", vec![k], Ty::Bool, 0b10)),
                "kap" => Some(("map_get_or", vec![k, val.clone()], val, 0b110 | RET_BITS)),
                "kulcsok" => Some(("map_keys", vec![], Ty::List(Box::new(k)), 0)),
                "ertekek" => Some(("map_values", vec![], Ty::List(Box::new(val)), 0)),
                _ => None,
            };
            if let Some((func, params, ret, bits)) = m {
                return Ok((Callee::Rt { func, recv: v, params, ret, bits, sor: false }, name.to_string()));
            }
        }
        if v.ty == Ty::Bajtok {
            if let Some((func, params, ret, sor)) = bajtok_method(name) {
                return Ok((Callee::Rt { func, recv: v, params, ret, bits: 0, sor }, name.to_string()));
            }
        }
        if let Ty::List(elem) = &v.ty {
            match list_method(name, elem) {
                Some(Ok((func, params, ret, bits))) => {
                    return Ok((Callee::Rt { func, recv: v, params, ret, bits, sor: false }, name.to_string()))
                }
                Some(Err(msg)) => return Err(CompileError::new(pos, msg)),
                None => {}
            }
        }
        // beépített listafüggvények
        if let Ty::List(elem) = &v.ty {
            let op = match name {
                "each" => Some(ListOp::Each),
                "map" => Some(ListOp::Map),
                "filter" => Some(ListOp::Filter),
                "reduce" => Some(ListOp::Reduce),
                "par_map" => Some(ListOp::ParMap),
                "par_filter" => Some(ListOp::ParFilter),
                "par_reduce" => Some(ListOp::ParReduce),
                _ => None,
            };
            if let Some(op) = op {
                let elem = elem.as_ref().clone();
                return Ok((Callee::ListOp(op, v, elem), name.to_string()));
            }
        }
        // függvény típusú rekordmező hívása: `r.kezelo(x)`
        if let Ty::Record(id, _) = &v.ty {
            let fields = self.program.records.borrow()[*id].fields.clone();
            if let Some(idx) = fields.iter().position(|(n, t)| n == name && matches!(t, Ty::Fn(..))) {
                let fty = fields[idx].1.clone();
                let field = TExpr { kind: TExprKind::Field(Box::new(v), idx), ty: fty };
                return Ok((Callee::Value(field), name.to_string()));
            }
        }
        // 1. látható függvény (saját modul vagy előtag nélküli import)
        if let Some(Symbol::Function(f)) = self.module_symbol(name) {
            return Ok((Callee::Function(f, Some(v)), name.to_string()));
        }
        if let Some(Symbol::GenFn { idx, .. }) = self.module_symbol(name) {
            return Ok((Callee::GenFn(*idx, Some(v), None), name.to_string()));
        }
        // 2/b. a fogadó felsorolt típusának modulja
        if let Ty::Enum(id, en_name) = &v.ty {
            let program: &'a Checker = self.program;
            let mi = program.enum_module[*id];
            if let Some(Symbol::Function(f)) = program.infos[mi].symbols.get(name) {
                if f.public || mi == self.module {
                    let full = format!("{}.{}", program.infos[mi].name, name);
                    return Ok((Callee::Function(f, Some(v)), full));
                }
                return Err(private_error(name, &program.infos[mi].name, pos));
            }
            return Err(CompileError::new(
                pos,
                format!("nincs '{}' függvény a(z) '{}' típushoz", name, en_name),
            ));
        }
        // 2. a fogadó rekordtípusának modulja
        if let Ty::Record(id, rec_name) = &v.ty {
            let program: &'a Checker = self.program;
            let mi = program.record_module.borrow()[*id];
            if let (Some(Symbol::GenFn { idx, public }), true) = (program.infos[mi].symbols.get(name), true) {
                if *public || mi == self.module {
                    return Ok((Callee::GenFn(*idx, Some(v), None), format!("{}.{}", program.infos[mi].name, name)));
                }
            }
            if let Some(Symbol::Function(f)) = program.infos[mi].symbols.get(name) {
                if f.public || mi == self.module {
                    let full = format!("{}.{}", program.infos[mi].name, name);
                    return Ok((Callee::Function(f, Some(v)), full));
                }
                return Err(private_error(name, &program.infos[mi].name, pos));
            }
            return Err(CompileError::new(
                pos,
                format!(
                    "nincs '{}' függvény a(z) '{}' típushoz (keresve: a látható függvények és a(z) '{}' modul)",
                    name, rec_name, program.infos[mi].name
                ),
            ));
        }
        Err(CompileError::new(
            pos,
            format!("nincs '{}' függvény a(z) '{}' típushoz", name, v.ty.name()),
        ))
    }

    fn call(&mut self, callee_expr: &Expr, args: &[Arg], pos: Pos, expected: Option<&Ty>) -> Result<TExpr> {
        if let ExprKind::Name(n) = &callee_expr.kind {
            if n == "hiba" && !self.is_variable(n) {
                return self.make_error(args, pos, expected);
            }
        }
        let (callee, full) = self.callee(callee_expr, pos)?;
        if self.const_ctx && !matches!(callee, Callee::Cast(_) | Callee::Record(_)) {
            return Err(CompileError::new(
                pos,
                "konstans kifejezésben függvényhívás nem állhat (csak átváltás és rekord létrehozása)",
            ));
        }
        if let Callee::Record(id) = callee {
            return self.record_ctor(id, &full, args, pos);
        }
        if let Callee::GenRecord(gi, kiirt) = callee {
            return self.gen_rekord(gi, kiirt, &full, args, pos, expected);
        }
        if let Callee::GenFn(gi, recv, kiirt) = callee {
            return self.gen_hivas(gi, recv, kiirt, args, pos, &full);
        }
        if let Callee::Valtozat(eid, nev) = &callee {
            return self.valtozat_letrehoz(*eid, nev, args, pos, true);
        }
        if let Some(a) = args.iter().find(|a| a.name.is_some()) {
            return Err(CompileError::new(
                a.name.as_ref().unwrap().1,
                "név szerinti argumentum csak rekord és változat létrehozásánál használható",
            ));
        }
        let arity = |n: usize| -> Result<()> {
            if args.len() != n {
                return Err(CompileError::new(
                    pos,
                    format!("a(z) '{}' {} argumentumot vár, de {} kapott", full, n, args.len()),
                ));
            }
            Ok(())
        };
        match callee {
            Callee::Valtozat(eid, nev) => self.valtozat_letrehoz(eid, &nev, args, pos, true),
            Callee::Cast(Ty::Bajtok) => self.bajtok_letrehoz(args, pos),
            // atom("név") (3.5): atom szövegből (futásidőben, nevenként egyszer létrehozva)
            Callee::Cast(Ty::Atom) => {
                arity(1)?;
                let v = self.value_expect(&args[0].value, None)?;
                match v.ty {
                    Ty::Atom => Ok(v),
                    Ty::Str => Ok(TExpr { kind: TExprKind::RtCall { func: "atom_szovegbol", args: vec![v], bits: 0 }, ty: Ty::Atom }),
                    _ => Err(CompileError::new(pos, format!("'{}' nem alakítható 'atom' típusúvá (csak string)", v.ty.name()))),
                }
            }
            Callee::Cast(target) => {
                arity(1)?;
                let v = self.value_expect(&args[0].value, None)?;
                let fix = matches!(target, Ty::Fixed(_) | Ty::F32) || matches!(v.ty, Ty::Fixed(_) | Ty::F32);
                let allowed = match target {
                    Ty::Int => matches!(v.ty, Ty::Int | Ty::Float | Ty::Bool | Ty::Fixed(_) | Ty::F32),
                    Ty::Float => matches!(v.ty, Ty::Int | Ty::Float | Ty::Fixed(_) | Ty::F32),
                    Ty::Fixed(_) | Ty::F32 => szamtipus(&v.ty),
                    Ty::Str => true,
                    _ => v.ty == target,
                };
                if !allowed {
                    return Err(CompileError::new(
                        pos,
                        format!("'{}' nem alakítható '{}' típusúvá", v.ty.name(), target.name()),
                    ));
                }
                if v.ty == target {
                    return Ok(v);
                }
                if fix && target != Ty::Str {
                    return Ok(TExpr { kind: TExprKind::Atvalt(Box::new(v), pos.line), ty: target });
                }
                Ok(TExpr { kind: TExprKind::Cast(Box::new(v)), ty: target })
            }
            Callee::Len(recv) => {
                let v = match recv {
                    Some(v) => {
                        arity(0)?;
                        v
                    }
                    None => {
                        arity(1)?;
                        self.value_expect(&args[0].value, None)?
                    }
                };
                if !matches!(v.ty, Ty::List(_) | Ty::Str | Ty::Map(..) | Ty::Bajtok) {
                    return Err(CompileError::new(pos, format!("len() listát, stringet vagy szótárt vár, nem '{}'", v.ty.name())));
                }
                Ok(TExpr { kind: TExprKind::Len(Box::new(v)), ty: Ty::Int })
            }
            Callee::Push(place, elem) => {
                arity(1)?;
                let v = self.value_expect(&args[0].value, Some(&elem))?;
                expect(&v, &elem, args[0].value.pos)?;
                Ok(TExpr { kind: TExprKind::Push(place, Box::new(v)), ty: Ty::Void })
            }
            Callee::Pop(place, elem) => {
                arity(0)?;
                Ok(TExpr { kind: TExprKind::Pop(place, pos.line), ty: elem })
            }
            Callee::Function(f, recv) if f.kulso.is_some() => {
                if recv.is_some() {
                    return Err(CompileError::new(pos, "extern függvény nem hívható pont-szintaxissal"));
                }
                arity(f.params.len())?;
                let mut targs = Vec::new();
                for (a, ty) in args.iter().zip(&f.params) {
                    let v = self.value_expect(&a.value, Some(ty))?;
                    expect(&v, ty, a.value.pos)?;
                    targs.push(v);
                }
                Ok(TExpr { kind: TExprKind::KulsoHivas { nev: f.symbol.clone(), args: targs }, ty: f.ret.clone() })
            }
            Callee::Function(f, _) if f.bpf.is_some() => Err(CompileError::new(
                pos,
                format!("a(z) '{}' BPF-program a kernelben fut, nem hívható; betöltés: bpf.betolt({}, …)", full, full),
            )),
            Callee::Function(f, recv) => {
                if f.is_entry_main {
                    return Err(CompileError::new(pos, "a 'main' függvény nem hívható"));
                }
                let mut targs = Vec::new();
                let mut params = f.params.iter();
                if let Some(r) = recv {
                    let Some(first) = params.next() else {
                        return Err(CompileError::new(
                            pos,
                            format!("a(z) '{}' paraméter nélküli, nem hívható pont-szintaxissal", full),
                        ));
                    };
                    expect(&r, first, callee_expr.pos)?;
                    targs.push(r);
                }
                let rest: Vec<&Ty> = params.collect();
                if rest.len() != args.len() {
                    return Err(CompileError::new(
                        pos,
                        format!("a(z) '{}' {} argumentumot vár, de {} kapott", full, rest.len(), args.len()),
                    ));
                }
                for (a, ty) in args.iter().zip(rest) {
                    let v = self.value_expect(&a.value, Some(ty))?;
                    expect(&v, ty, a.value.pos)?;
                    targs.push(v);
                }
                if f.is_async {
                    // async függvény hívása: a feladat elindul, az eredmény Task[T]
                    let ty = Ty::Task(Box::new(f.ret.clone()));
                    return Ok(TExpr { kind: TExprKind::Spawn { func: f.symbol.clone(), args: targs, vedett: None, halasztott: false }, ty });
                }
                Ok(TExpr { kind: TExprKind::Call { func: f.symbol.clone(), args: targs }, ty: f.ret.clone() })
            }
            Callee::Value(f) => {
                let Ty::Fn(params, ret) = f.ty.clone() else { unreachable!() };
                arity(params.len())?;
                let mut targs = Vec::new();
                for (a, ty) in args.iter().zip(&params) {
                    let v = self.value_expect(&a.value, Some(ty))?;
                    expect(&v, ty, a.value.pos)?;
                    targs.push(v);
                }
                Ok(TExpr { kind: TExprKind::CallValue { callee: Box::new(f), args: targs }, ty: *ret })
            }
            Callee::ListOp(op, list, elem) => self.list_op(op, list, elem, args, &full, pos),
            Callee::Builtin("io", name) if name == "print" => {
                arity(1)?;
                let v = self.value_expect(&args[0].value, None)?;
                Ok(TExpr { kind: TExprKind::Print(Box::new(v)), ty: Ty::Void })
            }
            Callee::Builtin(module, name) => self.builtin(module, &name, args, &full, pos),
            Callee::Rt { func, recv, params, ret, bits, sor } => {
                arity(params.len())?;
                let mut targs = vec![recv];
                for (a, ty) in args.iter().zip(&params) {
                    let v = self.value_expect(&a.value, Some(ty))?;
                    expect(&v, ty, a.value.pos)?;
                    targs.push(v);
                }
                if sor {
                    targs.push(TExpr { kind: TExprKind::Int(pos.line as i64), ty: Ty::Int });
                }
                Ok(TExpr { kind: TExprKind::RtCall { func, args: targs, bits }, ty: ret })
            }
            Callee::TaskGet(t, eredmeny) => {
                arity(0)?;
                Ok(TExpr { kind: TExprKind::Await(Box::new(t)), ty: eredmeny })
            }
            Callee::ListMut(op, place, elem) => {
                let params = match op {
                    ListMut::Torol => vec![Ty::Int],
                    ListMut::Beszur => vec![Ty::Int, elem],
                    ListMut::MapTorol => vec![elem], // itt az elem a kulcstípus
                    ListMut::BajtIr => vec![Ty::Int, u8_ty()],
                    ListMut::BajtPush => vec![u8_ty()],
                    ListMut::BajtPop => vec![],
                    ListMut::BajtHozzafuz => vec![Ty::Bajtok],
                };
                arity(params.len())?;
                let mut targs = Vec::new();
                for (a, ty) in args.iter().zip(&params) {
                    let v = self.value_expect(&a.value, Some(ty))?;
                    expect(&v, ty, a.value.pos)?;
                    targs.push(v);
                }
                let ty = if op == ListMut::BajtPop { u8_ty() } else { Ty::Void };
                Ok(TExpr { kind: TExprKind::ListMut { op, place, args: targs, line: pos.line }, ty })
            }
            Callee::Packed(rid, nev) => self.packed_hivas(rid, &nev, args, &full, pos),
            Callee::BpfUt(op, recv) => {
                arity(1)?;
                let ExprKind::Str(minta) = &args[0].value.kind else {
                    return Err(CompileError::new(args[0].value.pos, "az útvonal mintája szövegliterál legyen (a BPF-kód fordításkor ismert bájtokkal hasonlít)"));
                };
                if minta.is_empty() || minta.len() > 200 {
                    return Err(CompileError::new(args[0].value.pos, "a minta 1 … 200 bájt lehet"));
                }
                let m = TExpr { kind: TExprKind::Str(minta.clone()), ty: Ty::Str };
                Ok(TExpr { kind: TExprKind::Bpf(op, vec![recv, m]), ty: Ty::Bool })
            }
            Callee::Csatorna(elem) => {
                let elem = match (elem, expected) {
                    (Some(t), _) => t,
                    (None, Some(Ty::Csatorna(t))) => t.as_ref().clone(),
                    _ => {
                        return Err(CompileError::new(
                            pos,
                            "a csatorna elemtípusa nem kikövetkeztethető; írd ki: csatorna[int](16) vagy cs: Csatorna[int] = csatorna(16)",
                        ))
                    }
                };
                arity(1)?;
                let n = self.value_expect(&args[0].value, Some(&Ty::Int))?;
                expect(&n, &Ty::Int, args[0].value.pos)?;
                let kind = TExprKind::RtCall { func: "csatorna_uj", args: vec![n, int_expr(elem.fajta())], bits: 0 };
                Ok(TExpr { kind, ty: Ty::Csatorna(Box::new(elem)) })
            }
            Callee::Bpf { op, recv, ret, mezo } => {
                if !mezo {
                    arity(0)?;
                    return Ok(TExpr { kind: TExprKind::Bpf(op, vec![recv]), ty: ret });
                }
                arity(1)?;
                let off = self.value_expect(&args[0].value, Some(&Ty::Int))?;
                expect(&off, &Ty::Int, args[0].value.pos)?;
                let Ok(ConstVal::Int(n)) = fold(&off) else {
                    return Err(CompileError::new(
                        args[0].value.pos,
                        "a tracepoint mezőjének / a horog argumentumának sorszáma fordításkor ismert legyen (a kernel ellenőrzője csak állandó eltolást fogad el)",
                    ));
                };
                if let BpfOp::Arg(_) | BpfOp::Utvonal(_) = op {
                    if !(0..12).contains(&n) {
                        return Err(CompileError::new(args[0].value.pos, format!("a horog argumentumának sorszáma 0 … 11 lehet, nem {}", n)));
                    }
                    let op = if let BpfOp::Arg(_) = op { BpfOp::Arg(n as u32) } else { BpfOp::Utvonal(n as u32) };
                    return Ok(TExpr { kind: TExprKind::Bpf(op, vec![recv]), ty: ret });
                }
                if n < 0 || n > 4096 {
                    return Err(CompileError::new(args[0].value.pos, format!("a tracepoint mezőjének eltolása 0 … 4096 lehet, nem {}", n)));
                }
                Ok(TExpr { kind: TExprKind::Bpf(op, vec![recv, int_expr(n)]), ty: ret })
            }
            Callee::BpfMap(idx, nev, _) if self.program.bpf_mapok[idx].gyuru.is_some() => {
                let program: &'a Checker = self.program;
                let m = &program.bpf_mapok[idx];
                let rid = m.gyuru.unwrap();
                let rec_ty = Ty::Record(rid, program.records.borrow()[rid].name.clone());
                match nev.as_str() {
                    "kuld" => {
                        arity(1)?;
                        let v = self.value_expect(&args[0].value, Some(&rec_ty))?;
                        expect(&v, &rec_ty, args[0].value.pos)?;
                        Ok(TExpr { kind: TExprKind::RtCall { func: "bpf_gyuru_kuld", args: vec![int_expr(idx as i64), v], bits: 0 }, ty: Ty::Void })
                    }
                    "fogad" => {
                        arity(1)?;
                        let ms = self.value_expect(&args[0].value, Some(&Ty::Int))?;
                        expect(&ms, &Ty::Int, args[0].value.pos)?;
                        let func = format!("{}.fogad", m.nev);
                        self.kep.hiv(&func, pos);
                        Ok(TExpr { kind: TExprKind::Call { func, args: vec![ms] }, ty: Ty::hibas(rec_ty) })
                    }
                    _ => {
                        let g = kepesseg::rovid(&m.nev);
                        Err(CompileError::new(
                            pos,
                            format!("a gyűrűpuffer műveletei: {}.kuld(rekord) (a BPF-programban), {}.fogad(ms) (a vezérlőben)", g, g),
                        ))
                    }
                }
            }
            Callee::BpfMap(idx, nev, k) => {
                let line = int_expr(pos.line as i64);
                let (func, ty, kulcs) = match nev.as_str() {
                    "van" => ("bpf_map_van", Ty::Bool, true),
                    "torol" => ("bpf_map_torol", Ty::Void, true),
                    "kulcsok" => ("bpf_map_kulcsok", Ty::List(Box::new(k.clone())), false),
                    _ => return Err(CompileError::new(pos, bpf_map_hiba(&full))),
                };
                let mut targs = vec![int_expr(idx as i64)];
                if kulcs {
                    arity(1)?;
                    let key = self.value_expect(&args[0].value, Some(&k))?;
                    expect(&key, &k, args[0].value.pos)?;
                    targs.push(key);
                } else {
                    arity(0)?;
                }
                targs.push(line);
                Ok(TExpr { kind: TExprKind::RtCall { func, args: targs, bits: 0 }, ty })
            }
            Callee::Record(_) | Callee::GenRecord(..) | Callee::GenFn(..) => unreachable!(),
        }
    }

    /// Generikus függvény hívása: a típusparaméterek az argumentumokból (egyesítéssel), majd a
    /// példány (egyszer típuskombinációnként) és a hívás.
    fn gen_hivas(&mut self, gi: usize, recv: Option<TExpr>, kiirt: Option<Ty>, args: &[Arg], pos: Pos, full: &str) -> Result<TExpr> {
        let program: &'a Checker = self.program;
        let g = &program.gen_fns[gi];
        let tparams = &g.ast.tipus_parameterek;
        let imports: &'a Imports = &program.importok[g.modul];
        let adott = args.len() + recv.is_some() as usize;
        if adott != g.ast.params.len() {
            return Err(CompileError::new(
                pos,
                format!("a(z) '{}' {} argumentumot vár, de {} kapott", full, g.ast.params.len(), adott),
            ));
        }
        let mut subst: HashMap<String, Ty> = HashMap::new();
        if let Some(t) = kiirt {
            if tparams.len() != 1 {
                return Err(CompileError::new(pos, format!("a(z) '{}' {} típusparaméterű; a típusok az argumentumokból adódnak", full, tparams.len())));
            }
            subst.insert(tparams[0].clone(), t);
        }
        let mut ertekek = Vec::new();
        let mut maradek = args.iter();
        for (i, p) in g.ast.params.iter().enumerate() {
            let (v, vpos) = match (i, &recv) {
                (0, Some(r)) => (r.clone(), pos),
                _ => {
                    let a = maradek.next().expect("az argumentumszám ellenőrizve");
                    if let Some((_, npos)) = &a.name {
                        return Err(CompileError::new(*npos, "név szerinti argumentum csak rekord és változat létrehozásánál használható"));
                    }
                    // a várt típus a már ismert típusparaméterekkel (lambdánál a még ismeretlenek helyén Unknown)
                    let vart = if matches!(a.value.kind, ExprKind::Lambda { .. }) {
                        let mut u = subst.clone();
                        for t in tparams {
                            u.entry(t.clone()).or_insert(Ty::Unknown);
                        }
                        program.resolve_type_p(g.modul, imports, &p.ty, &u).ok()
                    } else {
                        program.resolve_type_p(g.modul, imports, &p.ty, &subst).ok()
                    };
                    (self.value_expect(&a.value, vart.as_ref())?, a.value.pos)
                }
            };
            program.egyesit(&p.ty, &v.ty, tparams, &mut subst).map_err(|m| CompileError::new(vpos, m))?;
            ertekek.push((v, vpos));
        }
        for t in tparams {
            if !subst.contains_key(t) {
                return Err(CompileError::new(
                    pos,
                    format!("a(z) '{}' típusparaméter nem kikövetkeztethető ebből a hívásból; írd ki: {}[típus](…)", t, full),
                ));
            }
        }
        let tys: Vec<Ty> = tparams.iter().map(|t| subst[t].clone()).collect();
        megkotes_ellenoriz(tparams, &g.ast.megkotesek, &tys, full, pos)?;
        let pd = program.fn_peldany(gi, tys)?;
        for ((v, vpos), pt) in ertekek.iter().zip(&pd.params) {
            expect(v, pt, *vpos)?;
        }
        let targs: Vec<TExpr> = ertekek.into_iter().map(|(v, _)| v).collect();
        if pd.is_async {
            let ty = Ty::Task(Box::new(pd.ret.clone()));
            return Ok(TExpr { kind: TExprKind::Spawn { func: pd.symbol, args: targs, vedett: None, halasztott: false }, ty });
        }
        Ok(TExpr { kind: TExprKind::Call { func: pd.symbol, args: targs }, ty: pd.ret })
    }

    /// Generikus rekord létrehozása: a típusargumentumok kiírva, a várt típusból, vagy a
    /// mezőértékekből adódnak.
    fn gen_rekord(&mut self, gi: usize, kiirt: Option<Vec<Ty>>, full: &str, args: &[Arg], pos: Pos, expected: Option<&Ty>) -> Result<TExpr> {
        let program: &'a Checker = self.program;
        let g = &program.gen_records[gi];
        if let Some(tys) = kiirt {
            let id = program.rekord_peldany(gi, tys, pos)?;
            return self.record_ctor(id, full, args, pos);
        }
        if let Some(Ty::Record(id, _)) = expected {
            if program.peldany_rekord_info.borrow().get(id).map(|(g2, _)| *g2) == Some(gi) {
                return self.record_ctor(*id, full, args, pos);
            }
        }
        let tparams = &g.ast.tipus_parameterek;
        let imports: &'a Imports = &program.importok[g.modul];
        let mut subst: HashMap<String, Ty> = HashMap::new();
        let mut ertekek = Vec::new();
        for a in args {
            let Some((nev, npos)) = &a.name else {
                return Err(CompileError::new(a.value.pos, format!("a rekord mezőit név szerint add meg: {}(mezo: …)", full)));
            };
            let Some(f) = g.ast.fields.iter().find(|f| f.name == *nev) else {
                return Err(CompileError::new(*npos, format!("a(z) '{}' rekordnak nincs '{}' mezője", full, nev)));
            };
            let vart = program.resolve_type_p(g.modul, imports, &f.ty, &subst).ok();
            let v = self.value_expect(&a.value, vart.as_ref())?;
            program.egyesit(&f.ty, &v.ty, tparams, &mut subst).map_err(|m| CompileError::new(a.value.pos, m))?;
            ertekek.push((nev.clone(), *npos, v, a.value.pos));
        }
        for t in tparams {
            if !subst.contains_key(t) {
                return Err(CompileError::new(
                    pos,
                    format!("a(z) '{}' típusparaméter nem kikövetkeztethető; írd ki a típust, pl. p: {}[int, …] = …", t, full),
                ));
            }
        }
        let tys: Vec<Ty> = tparams.iter().map(|t| subst[t].clone()).collect();
        let id = program.rekord_peldany(gi, tys, pos)?;
        self.record_ctor_kesz(id, full, ertekek, pos)
    }

    /// `Nev.olvas(adat, eltolas)` (bájtsorból vagy BPF-csomagból) és `Nev.meret()`.
    fn packed_hivas(&mut self, rid: RecordId, nev: &str, args: &[Arg], full: &str, pos: Pos) -> Result<TExpr> {
        let rec = self.program.records.borrow()[rid].clone();
        let rec_ty = Ty::Record(rid, rec.name.clone());
        let meret = rec.meret();
        let symbol = format!("{}.olvas", rec.symbol);
        let arity = |n: usize| -> Result<()> {
            if args.len() != n {
                return Err(CompileError::new(pos, format!("a(z) '{}' {} argumentumot vár, de {} kapott", full, n, args.len())));
            }
            Ok(())
        };
        match nev {
            "meret" => {
                arity(0)?;
                Ok(int_expr(meret as i64))
            }
            "olvas" => {
                arity(2)?;
                let adat = self.value_expect(&args[0].value, None)?;
                let off = self.value_expect(&args[1].value, Some(&Ty::Int))?;
                expect(&off, &Ty::Int, args[1].value.pos)?;
                let ty = Ty::hibas(rec_ty);
                match adat.ty {
                    Ty::Bajtok => Ok(TExpr { kind: TExprKind::Call { func: symbol, args: vec![adat, off] }, ty }),
                    Ty::BpfKorny(BpfKorny::Xdp) => Ok(TExpr { kind: TExprKind::Bpf(BpfOp::Olvas(rid), vec![adat, off]), ty }),
                    ref t => Err(CompileError::new(
                        args[0].value.pos,
                        format!("a(z) '{}' bájtsort (bajtok) vagy BPF-csomagot (bpf.Xdp) vár, nem '{}'", full, t.name()),
                    )),
                }
            }
            _ => Err(CompileError::new(
                pos,
                format!("a packed record függvényei: {}.olvas(adat, eltolas), {}.meret()", rec.name, rec.name),
            )),
        }
    }

    /// A `bpf` modul függvényei: betöltés (natív kódban) és a kernel segédfüggvényei (BPF-kódban).
    fn bpf_fn(&mut self, name: &str, args: &[Arg], full: &str, pos: Pos) -> Result<TExpr> {
        let arity = |n: usize| -> Result<()> {
            if args.len() != n {
                return Err(CompileError::new(pos, format!("a(z) '{}' {} argumentumot vár, de {} kapott", full, n, args.len())));
            }
            Ok(())
        };
        let op = match name {
            "pid" => BpfOp::Pid,
            "uid" => BpfOp::Uid,
            "ido" => BpfOp::Ido,
            "cpu" => BpfOp::Cpu,
            "veletlen" => BpfOp::Veletlen,
            "levalaszt" => {
                arity(1)?;
                let h = self.value_expect(&args[0].value, Some(&Ty::Int))?;
                expect(&h, &Ty::Int, args[0].value.pos)?;
                return Ok(TExpr { kind: TExprKind::RtCall { func: "bpf_levalaszt", args: vec![h], bits: 0 }, ty: Ty::Void });
            }
            "betolt" => {
                if args.is_empty() || args.len() > 2 {
                    return Err(CompileError::new(
                        pos,
                        "a bpf.betolt(program, felulet) a BPF-programot és (XDP-nél) a hálózati felület nevét várja",
                    ));
                }
                let a0 = &args[0].value;
                let sym = match &a0.kind {
                    ExprKind::Name(n) if !self.is_variable(n) => self.module_symbol(n),
                    ExprKind::Field(base, n) => match self.module_alias(base) {
                        Some(m) => self.qualified(m, n, a0.pos)?,
                        None => None,
                    },
                    _ => None,
                };
                let Some(Symbol::Function(FnInfo { bpf: Some(tipus), symbol, .. })) = sym else {
                    return Err(CompileError::new(a0.pos, "a bpf.betolt első argumentuma egy @bpf(\"…\") jelölésű függvény neve"));
                };
                let idx = self.program.bpf_programok.iter().position(|p| p.func == *symbol).expect("nyilvántartott BPF-program");
                let felulet = if tipus == "xdp" {
                    if args.len() != 2 {
                        return Err(CompileError::new(pos, "XDP-programhoz a hálózati felület neve is kell: bpf.betolt(program, \"eth0\")"));
                    }
                    let f = self.value_expect(&args[1].value, Some(&Ty::Str))?;
                    expect(&f, &Ty::Str, args[1].value.pos)?;
                    f
                } else {
                    if args.len() != 1 {
                        let mi = if tipus.starts_with("sched_ext/") { "az ütemezőnek" } else { "a tracepoint-programnak" };
                        return Err(CompileError::new(pos, format!("{} nincs felülete: bpf.betolt(program)", mi)));
                    }
                    TExpr { kind: TExprKind::Str(String::new()), ty: Ty::Str }
                };
                let args = vec![int_expr(idx as i64), felulet, int_expr(pos.line as i64)];
                return Ok(TExpr { kind: TExprKind::RtCall { func: "bpf_betolt", args, bits: 0 }, ty: Ty::hibas(Ty::Int) });
            }
            _ => return Err(CompileError::new(pos, format!("ismeretlen függvény: '{}'", full))),
        };
        arity(0)?;
        Ok(TExpr { kind: TExprKind::Bpf(op, vec![]), ty: Ty::Int })
    }

    /// `hiba(uzenet)`: hibaérték; a típusát (T!) a környezet adja.
    fn make_error(&mut self, args: &[Arg], pos: Pos, expected: Option<&Ty>) -> Result<TExpr> {
        let Some(ty @ Ty::Fallible(_, hiba_ty)) = expected else {
            return Err(CompileError::new(
                pos,
                "hiba(...) csak T! típusú helyen használható (pl. return hiba(\"...\") egy -> T! függvényben)",
            ));
        };
        if args.len() != 1 || args[0].name.is_some() {
            return Err(CompileError::new(pos, format!("a hiba(...) egy '{}' értéket vár", hiba_ty.name())));
        }
        let msg = self.value_expect(&args[0].value, Some(hiba_ty))?;
        expect(&msg, hiba_ty, args[0].value.pos)?;
        Ok(TExpr { kind: TExprKind::MakeErr(Box::new(msg)), ty: ty.clone() })
    }

    /// Beépített modulok függvényei.
    fn builtin(&mut self, module: &str, name: &str, args: &[Arg], full: &str, pos: Pos) -> Result<TExpr> {
        if module == "math" {
            return self.math(name, args, full, pos);
        }
        if module == "gpu" {
            return self.gpu(name, args, full, pos);
        }
        if module == "bit" {
            return self.bit(name, args, full, pos);
        }
        if module == "bpf" {
            return self.bpf_fn(name, args, full, pos);
        }
        if (module, name) == ("rendszer", "vedett") {
            return self.vedett(args, full, pos);
        }
        if let Some((func, params, ret)) = rendszer_fn(module, name) {
            if args.len() != params.len() {
                return Err(CompileError::new(
                    pos,
                    format!("a(z) '{}' {} argumentumot vár, de {} kapott", full, params.len(), args.len()),
                ));
            }
            let mut targs = Vec::new();
            for (a, ty) in args.iter().zip(&params) {
                let v = self.value_expect(&a.value, Some(ty))?;
                expect(&v, ty, a.value.pos)?;
                targs.push(v);
            }
            return Ok(TExpr { kind: TExprKind::RtCall { func, args: targs, bits: 0 }, ty: ret });
        }
        let (b, params, ret): (Builtin, Vec<Ty>, Ty) = match (module, name) {
            ("io", "sor") => (Builtin::IoSor, vec![], Ty::Task(Box::new(Ty::Str))),
            ("ido", "var") => (Builtin::IdoVar, vec![Ty::Int], Ty::Task(Box::new(Ty::Void))),
            ("ido", "utana") => (Builtin::IdoUtana, vec![Ty::Int, Ty::Fn(vec![], Box::new(Ty::Void))], Ty::Void),
            ("ido", "most") => (Builtin::IdoMost, vec![], Ty::Int),
            ("fajl", "olvas") => {
                (Builtin::FajlOlvas, vec![Ty::Str], Ty::Task(Box::new(Ty::hibas(Ty::Str))))
            }
            ("fajl", "ir") => {
                (Builtin::FajlIr, vec![Ty::Str, Ty::Str], Ty::Task(Box::new(Ty::hibas(Ty::Void))))
            }
            ("fajl", "letezik") => (Builtin::FajlLetezik, vec![Ty::Str], Ty::Bool),
            ("fajl", "olvas_bajtok") => {
                let bytes = Ty::List(Box::new(Ty::Int));
                (Builtin::FajlOlvasBajtok, vec![Ty::Str], Ty::Task(Box::new(Ty::hibas(bytes))))
            }
            ("fajl", "ir_bajtok") => (
                Builtin::FajlIrBajtok,
                vec![Ty::Str, Ty::List(Box::new(Ty::Int))],
                Ty::Task(Box::new(Ty::hibas(Ty::Void))),
            ),
            ("io", "argumentumok") => (Builtin::IoArgumentumok, vec![], Ty::List(Box::new(Ty::Str))),
            ("io", "kilep") => (Builtin::IoKilep, vec![Ty::Int], Ty::Void),
            ("rendszer", "indit") => (
                Builtin::RendszerIndit,
                vec![Ty::Str, Ty::List(Box::new(Ty::Str))],
                Ty::hibas(Ty::Int),
            ),
            ("rendszer", "fut") => (Builtin::RendszerFut, vec![Ty::Int], Ty::Bool),
            ("rendszer", "leallit") => (Builtin::RendszerLeallit, vec![Ty::Int], Ty::Bool),
            ("rendszer", "futtat") => (
                Builtin::RendszerFuttat,
                vec![Ty::Str, Ty::List(Box::new(Ty::Str))],
                Ty::Task(Box::new(Ty::hibas(Ty::Int))),
            ),
            ("rendszer", "kimenet") => (
                Builtin::RendszerKimenet,
                vec![Ty::Str, Ty::List(Box::new(Ty::Str))],
                Ty::Task(Box::new(Ty::hibas(Ty::Str))),
            ),
            ("ido", "mind") => {
                if args.len() != 1 {
                    return Err(CompileError::new(pos, format!("a(z) '{}' 1 argumentumot vár", full)));
                }
                let v = self.value_expect(&args[0].value, None)?;
                let inner = match &v.ty {
                    Ty::List(t) => match t.as_ref() {
                        Ty::Task(r) if **r != Ty::Void => Some(r.as_ref().clone()),
                        _ => None,
                    },
                    _ => None,
                };
                let Some(inner) = inner else {
                    return Err(CompileError::new(
                        args[0].value.pos,
                        format!("az ido.mind értéket adó feladatok listáját várja ([Task[T]]), nem '{}'", v.ty.name()),
                    ));
                };
                let ty = Ty::Task(Box::new(Ty::List(Box::new(inner))));
                return Ok(TExpr { kind: TExprKind::Builtin(Builtin::IdoMind, vec![v]), ty });
            }
            _ => return Err(CompileError::new(pos, format!("ismeretlen függvény: '{}'", full))),
        };
        if args.len() != params.len() {
            return Err(CompileError::new(
                pos,
                format!("a(z) '{}' {} argumentumot vár, de {} kapott", full, params.len(), args.len()),
            ));
        }
        let mut targs = Vec::new();
        for (a, ty) in args.iter().zip(&params) {
            let v = self.value_expect(&a.value, Some(ty))?;
            expect(&v, ty, a.value.pos)?;
            targs.push(v);
        }
        Ok(TExpr { kind: TExprKind::Builtin(b, targs), ty: ret })
    }

    /// Felsorolt típusra mutató kifejezés: `Enum` vagy `modul.Enum` (változó nem lehet).
    fn enum_of(&self, e: &Expr) -> Option<usize> {
        match &e.kind {
            ExprKind::Name(n) if !self.is_variable(n) => match self.module_symbol(n) {
                Some(Symbol::Enum { id, .. }) => Some(*id),
                _ => None,
            },
            ExprKind::Field(base, n) => {
                let m = self.module_alias(base)?;
                match self.program.lookup_qualified(self.imports, m, n, e.pos).ok()? {
                    Some(Symbol::Enum { id, .. }) => Some(*id),
                    _ => None,
                }
            }
            _ => None,
        }
    }

    /// `Enum.Valtozat` vagy `Enum.Valtozat(a, b)` / `Enum.Valtozat(mezo: a)`.
    fn valtozat_letrehoz(&mut self, eid: usize, nev: &str, args: &[Arg], pos: Pos, hivas: bool) -> Result<TExpr> {
        let en = &self.program.enums[eid];
        let Some(idx) = en.variants.iter().position(|(n, _, _)| n == nev) else {
            let nevek: Vec<&str> = en.variants.iter().map(|(n, _, _)| n.as_str()).collect();
            return Err(CompileError::new(
                pos,
                format!("a(z) '{}' típusnak nincs '{}' változata (változatai: {})", en.name, nev, nevek.join(", ")),
            ));
        };
        let (_, rid, mezok) = en.variants[idx].clone();
        let ty = Ty::Enum(eid, en.name.clone());
        if !hivas && !mezok.is_empty() {
            return Err(CompileError::new(
                pos,
                format!("a(z) '{}.{}' változatnak {} mezője van: {}.{}(…)", en.name, nev, mezok.len(), en.name, nev),
            ));
        }
        if args.len() != mezok.len() {
            return Err(CompileError::new(
                pos,
                format!("a(z) '{}.{}' {} értéket vár, de {} kapott", en.name, nev, mezok.len(), args.len()),
            ));
        }
        let mut ertekek = vec![TExpr { kind: TExprKind::Int(idx as i64), ty: Ty::Int }];
        let mut hely: Vec<Option<TExpr>> = vec![None; mezok.len()];
        for (i, a) in args.iter().enumerate() {
            let j = match &a.name {
                Some((n, npos)) => mezok.iter().position(|(m, _)| m == n).ok_or_else(|| {
                    CompileError::new(*npos, format!("a(z) '{}.{}' változatnak nincs '{}' mezője", en.name, nev, n))
                })?,
                None => i,
            };
            if hely[j].is_some() {
                return Err(CompileError::new(a.value.pos, format!("a(z) '{}' mező kétszer szerepel", mezok[j].0)));
            }
            let v = self.value_expect(&a.value, Some(&mezok[j].1))?;
            expect(&v, &mezok[j].1, a.value.pos)?;
            hely[j] = Some(v);
        }
        ertekek.extend(hely.into_iter().map(Option::unwrap));
        Ok(TExpr { kind: TExprKind::Record(rid, ertekek), ty })
    }

    /// `match`: a vizsgált érték egy rejtett változóba kerül, az ágak if-láncra fordulnak.
    /// 3.5: atom és ennes is illeszthető (ennes-minta, benne kötéssel), és az ágnak lehet
    /// őrfeltétele (`minta when feltétel =>`). Őrfeltételnél a lefordítás rejtett jelzővel megy:
    /// `if not jelzo and teszt { kötések; if őr { jelzo = true; törzs } }` – hamis őrnél a következő ág jön.
    fn match_stmt(&mut self, value: &Expr, arms: &[MatchArm], pos: Pos) -> Result<TStmt> {
        let v = self.value_expect(value, None)?;
        let ty = v.ty.clone();
        let enum_id = match &ty {
            Ty::Enum(id, _) => Some(*id),
            Ty::Int | Ty::Str | Ty::Bool | Ty::Fixed(_) | Ty::Atom | Ty::Tuple(_) => None,
            t => {
                return Err(CompileError::new(
                    value.pos,
                    format!("match felsorolt típuson, egész számon, szövegen, logikai értéken, atomon vagy ennesen lehet, nem '{}'-n", t.name()),
                ))
            }
        };
        let tmp = self.hidden_local("__match", ty.clone());
        let mut eleje = vec![TStmt::Store(TPlace { root: Root::Local(tmp), root_ty: ty.clone(), path: Vec::new() }, v)];
        let van_or = arms.iter().any(|a| a.guard.is_some());
        let jelzo = if van_or { Some(self.hidden_local("__illeszkedett", Ty::Bool)) } else { None };
        if let Some(j) = jelzo {
            eleje.push(TStmt::Store(TPlace { root: Root::Local(j), root_ty: Ty::Bool, path: Vec::new() }, TExpr { kind: TExprKind::Bool(false), ty: Ty::Bool }));
        }
        let mut agak: Vec<(TExpr, Vec<TStmt>)> = Vec::new();
        let mut maradek: Option<Vec<TStmt>> = None;
        let mut latott = HashSet::new();
        for arm in arms {
            let minta_lista = &arm.patterns;
            if maradek.is_some() {
                return Err(CompileError::new(minta_lista[0].pos, "a '_' ág után nem állhat több ág (sosem futna)"));
            }
            let mut feltetel: Option<TExpr> = None;
            let mut kotesek: Vec<(String, Pos, TExpr)> = Vec::new();
            let mut vadkartya = false;
            for p in minta_lista {
                let hozzaferes = TExpr { kind: TExprKind::Local(tmp), ty: ty.clone() };
                let latott_ide = if arm.guard.is_none() { Some(&mut latott) } else { None };
                let (c, mindig) = self.minta(p, hozzaferes, enum_id, true, minta_lista.len() > 1, latott_ide, &mut kotesek)?;
                if mindig {
                    vadkartya = true;
                }
                if let Some(c) = c {
                    feltetel = Some(match feltetel {
                        None => c,
                        Some(f) => TExpr { kind: TExprKind::Binary(BinOp::Or, Box::new(f), Box::new(c), 0), ty: Ty::Bool },
                    });
                }
            }
            // a mindig illeszkedő minta (`_`, puszta kötés) a többit is lefedi
            if vadkartya {
                feltetel = None;
            }
            self.scopes.push(HashMap::new());
            let mut test = Vec::new();
            for (nev, bpos, ertek) in kotesek {
                let mty = ertek.ty.clone();
                let id = self.declare(&nev, mty.clone(), bpos)?;
                test.push(TStmt::Store(TPlace { root: Root::Local(id), root_ty: mty, path: Vec::new() }, ertek));
            }
            let or = match &arm.guard {
                Some(g) => {
                    self.top_level = false;
                    let gv = self.value_expect(g, Some(&Ty::Bool))?;
                    expect(&gv, &Ty::Bool, g.pos)?;
                    Some(gv)
                }
                None => None,
            };
            let blokk: Result<Vec<TStmt>> = arm.body.iter().map(|s| self.statement(s)).collect();
            self.scopes.pop();
            let blokk = blokk?;
            match jelzo {
                None => {
                    test.extend(blokk);
                    match feltetel {
                        None => maradek = Some(test),
                        Some(f) => agak.push((f, test)),
                    }
                }
                Some(j) => {
                    // őrfeltételes lefordítás: minden ág külön if, a jelző zárja ki a többit
                    let jelzo_ki = |igaz: bool| TStmt::Store(TPlace { root: Root::Local(j), root_ty: Ty::Bool, path: Vec::new() }, TExpr { kind: TExprKind::Bool(igaz), ty: Ty::Bool });
                    let mut torzs = vec![jelzo_ki(true)];
                    torzs.extend(blokk);
                    match or {
                        Some(g) => test.push(TStmt::If { branches: vec![(g, torzs)], else_body: Vec::new() }),
                        None => test.extend(torzs),
                    }
                    let nem_volt = TExpr {
                        kind: TExprKind::Unary(UnOp::Not, Box::new(TExpr { kind: TExprKind::Local(j), ty: Ty::Bool })),
                        ty: Ty::Bool,
                    };
                    let f = match feltetel {
                        None => nem_volt,
                        Some(f) => TExpr { kind: TExprKind::Binary(BinOp::And, Box::new(nem_volt), Box::new(f), 0), ty: Ty::Bool },
                    };
                    eleje.push(TStmt::If { branches: vec![(f, test)], else_body: Vec::new() });
                    if vadkartya && arm.guard.is_none() {
                        maradek = Some(Vec::new());
                    }
                }
            }
        }
        if maradek.is_none() {
            match enum_id {
                Some(eid) => {
                    let en = &self.program.enums[eid];
                    let hianyzo: Vec<&str> = en
                        .variants
                        .iter()
                        .enumerate()
                        .filter(|(i, _)| !latott.contains(i))
                        .map(|(_, (n, _, _))| n.as_str())
                        .collect();
                    if !hianyzo.is_empty() {
                        let or_megj = if van_or { " – az őrfeltételes (when) ág nem számít bele" } else { "" };
                        return Err(CompileError::new(pos, format!("a match nem teljes: hiányzik: {} (vagy egy _ ág){}", hianyzo.join(", "), or_megj)));
                    }
                }
                None => {
                    let mi = match &ty {
                        Ty::Atom => "a többi atomra",
                        Ty::Tuple(_) => "a többi ennesre",
                        _ => "a többi értékre",
                    };
                    let or_megj = if van_or { "; az őrfeltételes (when) ág nem számít bele" } else { "" };
                    return Err(CompileError::new(pos, format!("a match nem teljes: egy '_' ág kell ({}){}", mi, or_megj)));
                }
            }
        }
        if jelzo.is_none() {
            if agak.is_empty() {
                eleje.extend(maradek.unwrap_or_default());
            } else {
                eleje.push(TStmt::If { branches: agak, else_body: maradek.unwrap_or_default() });
            }
        }
        Ok(TStmt::If { branches: vec![(TExpr { kind: TExprKind::Bool(true), ty: Ty::Bool }, eleje)], else_body: Vec::new() })
    }

    /// Egy minta illesztése a `hozzaferes` értékre: (feltétel – `None`, ha nincs mit vizsgálni;
    /// mindig illeszkedik-e). A kötött nevek a `kotesek`-be kerülnek (név, hely, az érték elérése).
    /// `felso`: a match legkülső mintája (ott a puszta név felsorolt változat); `tobb`: `|`-vel
    /// összekapcsolt minták egyike (ilyenkor nem köthet nevet); `latott`: a felső szintű, őr nélküli
    /// változatok a teljesség vizsgálatához.
    #[allow(clippy::too_many_arguments)]
    fn minta(
        &mut self,
        p: &Pattern,
        hozzaferes: TExpr,
        enum_id: Option<usize>,
        felso: bool,
        tobb: bool,
        latott: Option<&mut HashSet<usize>>,
        kotesek: &mut Vec<(String, Pos, TExpr)>,
    ) -> Result<(Option<TExpr>, bool)> {
        let ty = hozzaferes.ty.clone();
        let egyenlo = |a: TExpr, b: TExpr, line: usize| TExpr { kind: TExprKind::Binary(BinOp::Eq, Box::new(a), Box::new(b), line), ty: Ty::Bool };
        let kot = |nev: &str, bpos: Pos, ertek: TExpr, kotesek: &mut Vec<(String, Pos, TExpr)>| -> Result<()> {
            if tobb {
                return Err(CompileError::new(bpos, "a '|'-vel összekapcsolt minták nem köthetnek neveket"));
            }
            if kotesek.iter().any(|(n, _, _)| n == nev) {
                return Err(CompileError::new(bpos, format!("a(z) '{}' név kétszer szerepel a mintában", nev)));
            }
            kotesek.push((nev.to_string(), bpos, ertek));
            Ok(())
        };
        match &p.kind {
            PatternKind::Wild => Ok((None, true)),
            PatternKind::Lit(e) => {
                if enum_id.is_some() {
                    return Err(CompileError::new(p.pos, format!("a '{}' típusú értéknél a minta változat legyen", ty.name())));
                }
                if !matches!(ty, Ty::Int | Ty::Str | Ty::Bool | Ty::Fixed(_) | Ty::Atom) {
                    return Err(CompileError::new(p.pos, format!("a(z) '{}' típusú elemre nem illeszthető literál", ty.name())));
                }
                self.top_level = false;
                let lv = self.value_expect(e, Some(&ty))?;
                expect(&lv, &ty, e.pos)?;
                Ok((Some(egyenlo(hozzaferes, lv, p.pos.line)), false))
            }
            PatternKind::Name(n) => {
                // ennesben: felsorolt változat, ha az elem típusában van ilyen; különben kötés
                if let Some(eid) = enum_id {
                    if self.program.enums[eid].variants.iter().any(|(vn, _, _)| vn == n) {
                        let v = Pattern { kind: PatternKind::Variant { path: vec![n.clone()], binds: Vec::new() }, pos: p.pos };
                        return self.minta(&v, hozzaferes, enum_id, felso, tobb, latott, kotesek);
                    }
                }
                kot(n, p.pos, hozzaferes, kotesek)?;
                Ok((None, true))
            }
            PatternKind::Tuple(elemek) => {
                let Ty::Tuple(tagok) = &ty else {
                    return Err(CompileError::new(p.pos, format!("ennes-minta '{}' típusú értékre nem illeszthető", ty.name())));
                };
                if tagok.len() != elemek.len() {
                    return Err(CompileError::new(
                        p.pos,
                        format!("az ennesnek {} eleme van, a mintának {}", tagok.len(), elemek.len()),
                    ));
                }
                let mut feltetel: Option<TExpr> = None;
                let mut mindig = true;
                for (i, (em, et)) in elemek.iter().zip(tagok.clone()).enumerate() {
                    let elem = TExpr { kind: TExprKind::Field(Box::new(hozzaferes.clone()), i), ty: et.clone() };
                    let eid = match &et {
                        Ty::Enum(id, _) => Some(*id),
                        _ => None,
                    };
                    let (c, m) = self.minta(em, elem, eid, false, tobb, None, kotesek)?;
                    mindig &= m;
                    if let Some(c) = c {
                        feltetel = Some(match feltetel {
                            None => c,
                            Some(f) => TExpr { kind: TExprKind::Binary(BinOp::And, Box::new(f), Box::new(c), 0), ty: Ty::Bool },
                        });
                    }
                }
                Ok((feltetel, mindig))
            }
            PatternKind::Variant { path, binds } => {
                let Some(eid) = enum_id else {
                    // felső szinten nem felsorolt értéknél a puszta név kötés (`n when n > 0 =>`)
                    if felso && path.len() == 1 && binds.is_empty() && matches!(ty, Ty::Int | Ty::Str | Ty::Bool | Ty::Fixed(_) | Ty::Atom | Ty::Tuple(_)) {
                        kot(&path[0], p.pos, hozzaferes, kotesek)?;
                        return Ok((None, true));
                    }
                    return Err(CompileError::new(p.pos, format!("a(z) '{}' típusú értéknél a minta literál vagy _ legyen", ty.name())));
                };
                let en = &self.program.enums[eid];
                let nev = path.last().unwrap();
                if path.len() > 1 && path[path.len() - 2] != en.name {
                    return Err(CompileError::new(p.pos, format!("a minta a(z) '{}' típus változata legyen, nem '{}'", en.name, path.join("."))));
                }
                let Some(idx) = en.variants.iter().position(|(n, _, _)| n == nev) else {
                    let nevek: Vec<&str> = en.variants.iter().map(|(n, _, _)| n.as_str()).collect();
                    return Err(CompileError::new(p.pos, format!("a(z) '{}' típusnak nincs '{}' változata (változatai: {})", en.name, nev, nevek.join(", "))));
                };
                if let Some(latott) = latott {
                    if !latott.insert(idx) {
                        return Err(CompileError::new(p.pos, format!("a(z) '{}' változat már szerepelt egy korábbi ágban", nev)));
                    }
                }
                let mezok = en.variants[idx].2.clone();
                if !binds.is_empty() {
                    if binds.len() != mezok.len() {
                        return Err(CompileError::new(p.pos, format!("a(z) '{}' változatnak {} mezője van, a minta {} nevet köt", nev, mezok.len(), binds.len())));
                    }
                    for (i, (b, bpos)) in binds.iter().enumerate() {
                        if b != "_" {
                            let ertek = TExpr { kind: TExprKind::Field(Box::new(hozzaferes.clone()), i + 1), ty: mezok[i].1.clone() };
                            kot(b, *bpos, ertek, kotesek)?;
                        }
                    }
                }
                let cimke = TExpr { kind: TExprKind::Field(Box::new(hozzaferes), 0), ty: Ty::Int };
                let szam = TExpr { kind: TExprKind::Int(idx as i64), ty: Ty::Int };
                Ok((Some(egyenlo(cimke, szam, p.pos.line)), false))
            }
        }
    }

    /// `bajtok()`, `bajtok("szöveg")`, `bajtok([1, 2])`, `bajtok(n)` (n nulla bájt)
    fn bajtok_letrehoz(&mut self, args: &[Arg], pos: Pos) -> Result<TExpr> {
        let line = || TExpr { kind: TExprKind::Int(pos.line as i64), ty: Ty::Int };
        let hivas = |func: &'static str, args: Vec<TExpr>| TExpr { kind: TExprKind::RtCall { func, args, bits: 0 }, ty: Ty::Bajtok };
        match args {
            [] => Ok(hivas("bajtok_nullak", vec![TExpr { kind: TExprKind::Int(0), ty: Ty::Int }, line()])),
            [a] => {
                let v = self.value_expect(&a.value, Some(&Ty::List(Box::new(u8_ty()))))?;
                Ok(match &v.ty {
                    Ty::Bajtok => v,
                    Ty::Str => hivas("bajtok_szovegbol", vec![v]),
                    Ty::Int => hivas("bajtok_nullak", vec![v, line()]),
                    Ty::List(e) if matches!(**e, Ty::Int) || **e == u8_ty() => hivas("bajtok_listabol", vec![v, line()]),
                    t => {
                        return Err(CompileError::new(
                            a.value.pos,
                            format!("a bájtsor szövegből, [u8] / [int] listából vagy hosszból (int) készülhet, nem '{}'-ből", t.name()),
                        ))
                    }
                })
            }
            _ => Err(CompileError::new(pos, "a 'bajtok' legfeljebb 1 argumentumot vár")),
        }
    }

    /// `rendszer.vedett(munka(x))`: az async hívás feladata védetten indul – a benne történő
    /// futásidejű hiba nem állítja le a programot, hanem a feladat `T!` hibaértékkel fejeződik be.
    fn vedett(&mut self, args: &[Arg], full: &str, pos: Pos) -> Result<TExpr> {
        if args.len() != 1 {
            return Err(CompileError::new(pos, format!("a(z) '{}' 1 argumentumot vár (egy async függvény hívását)", full)));
        }
        let v = self.value_expect(&args[0].value, None)?;
        let TExprKind::Spawn { func, args: targs, vedett: None, halasztott } = v.kind else {
            return Err(CompileError::new(
                args[0].value.pos,
                format!(
                    "a(z) '{}' egy async függvény hívását várja, pl. {}(munka(x)) – a feladatnak védetten kell indulnia",
                    full, full
                ),
            ));
        };
        let Ty::Task(inner) = v.ty else { unreachable!() };
        let (mod_, eredmeny) = match *inner {
            Ty::Fallible(t, e) => {
                if *e != Ty::Str {
                    return Err(CompileError::new(
                        pos,
                        format!("a {} csak szöveges hibájú (T!) függvénnyel használható, ez '{}' hibát ad", full, e.name()),
                    ));
                }
                (0, Ty::Fallible(t, e))
            }
            Ty::Void => (1, Ty::hibas(Ty::Void)),
            Ty::Int => (2, Ty::hibas(Ty::Int)),
            Ty::Float => (3, Ty::hibas(Ty::Float)),
            Ty::Bool => (4, Ty::hibas(Ty::Bool)),
            t => (5, Ty::hibas(t)),
        };
        Ok(TExpr {
            kind: TExprKind::Spawn { func, args: targs, vedett: Some(mod_), halasztott },
            ty: Ty::Task(Box::new(eredmeny)),
        })
    }

    /// A `gpu` modul: adatpárhuzamos műveletek számlistákon (a lambdából GPU-kernel készül).
    fn gpu(&mut self, name: &str, args: &[Arg], full: &str, pos: Pos) -> Result<TExpr> {
        let prim = |t: &Ty| matches!(t, Ty::Int | Ty::Float | Ty::Bool | Ty::F32 | Ty::Fixed(_));
        match name {
            "elerheto" | "eszkoz" => {
                if !args.is_empty() {
                    return Err(CompileError::new(pos, format!("a(z) '{}' nem vár argumentumot", full)));
                }
                let (func, ty) = if name == "elerheto" { ("gpu_elerheto", Ty::Bool) } else { ("gpu_eszkoz", Ty::Str) };
                return Ok(TExpr { kind: TExprKind::RtCall { func, args: vec![], bits: 0 }, ty });
            }
            "map" | "reduce" | "zip" => {}
            _ => return Err(CompileError::new(pos, format!("ismeretlen függvény: '{}'", full))),
        }
        let op = match name {
            "map" => GpuOp::Map,
            "zip" => GpuOp::Zip,
            _ => GpuOp::Reduce,
        };
        let want = if op == GpuOp::Map { 2 } else { 3 };
        if args.len() != want {
            return Err(CompileError::new(
                pos,
                format!("a(z) '{}' {} argumentumot vár, de {} kapott", full, want, args.len()),
            ));
        }
        // a bemenő lista eleme szám, bool, vagy (map / zip esetén) csupa ilyen mezőjű rekord
        let elem_ok = |this: &Self, t: &Ty, e: &Expr| -> Result<Ty> {
            if prim(t) {
                return Ok(t.clone());
            }
            if let Ty::Record(id, _) = t {
                if op == GpuOp::Reduce {
                    return Err(CompileError::new(
                        e.pos,
                        format!("a(z) '{}' rekordlistán nem használható (a map és a zip igen)", full),
                    ));
                }
                let rec = this.program.records.borrow()[*id].clone();
                if let Some((mezo, mt)) = rec.fields.iter().find(|(_, mt)| !prim(mt)) {
                    return Err(CompileError::new(
                        e.pos,
                        format!(
                            "a(z) '{}' rekordelemének minden mezője szám vagy bool legyen, de '{}.{}' típusa '{}'",
                            full,
                            rec.name,
                            mezo,
                            mt.name()
                        ),
                    ));
                }
                return Ok(t.clone());
            }
            Err(CompileError::new(
                e.pos,
                format!("a(z) '{}' szám, bool vagy rekord elemű listát vár, nem '{}'", full, t.name()),
            ))
        };
        let list = self.value_expect(&args[0].value, None)?;
        let elem = match &list.ty {
            Ty::List(e) => elem_ok(self, e, &args[0].value)?,
            other => {
                return Err(CompileError::new(
                    args[0].value.pos,
                    format!("a(z) '{}' szám, bool vagy rekord elemű listát vár, nem '{}'", full, other.name()),
                ))
            }
        };
        let fn_arg = &args[want - 1].value;
        let (init, expected) = match op {
            GpuOp::Map => (None, Ty::Fn(vec![elem.clone()], Box::new(Ty::Unknown))),
            GpuOp::Zip => {
                let masik = self.value_expect(&args[1].value, None)?;
                let elem2 = match &masik.ty {
                    Ty::List(e) => elem_ok(self, e, &args[1].value)?,
                    other => {
                        return Err(CompileError::new(
                            args[1].value.pos,
                            format!("a(z) '{}' szám, bool vagy rekord elemű listát vár, nem '{}'", full, other.name()),
                        ))
                    }
                };
                (Some(Box::new(masik)), Ty::Fn(vec![elem.clone(), elem2], Box::new(Ty::Unknown)))
            }
            GpuOp::Reduce => {
                let init = self.value_expect(&args[1].value, Some(&elem))?;
                expect(&init, &elem, args[1].value.pos)?;
                (Some(Box::new(init)), Ty::Fn(vec![elem.clone(), elem.clone()], Box::new(elem.clone())))
            }
        };
        let f = self.value_expect(fn_arg, Some(&expected))?;
        let result = match (&f.ty, op) {
            (Ty::Fn(p, r), GpuOp::Map) if p.as_slice() == [elem.clone()] && prim(r) => Ty::List(r.clone()),
            (Ty::Fn(p, r), GpuOp::Zip) if p.len() == 2 && p[0] == elem && prim(r) => Ty::List(r.clone()),
            (t, GpuOp::Reduce) if *t == expected => elem.clone(),
            (t, _) => {
                let need = match op {
                    GpuOp::Map => format!("fn({}) -> szám vagy bool", elem.name()),
                    GpuOp::Zip => format!("{} -> szám vagy bool", expected.name().trim_end_matches(" -> ?")),
                    GpuOp::Reduce => expected.name(),
                };
                return Err(CompileError::new(
                    fn_arg.pos,
                    format!("a(z) '{}' ilyen függvényt vár: {}, de ez '{}'", full, need, t.name()),
                ));
            }
        };
        if !matches!(f.kind, TExprKind::Closure { .. } | TExprKind::FnRef(_)) {
            return Err(CompileError::new(
                fn_arg.pos,
                "a GPU-n futó függvény lambda vagy nevesített függvény lehet (nem változóban tárolt érték)",
            ));
        }
        let kind = TExprKind::Gpu {
            op,
            list: Box::new(list),
            func: Box::new(f),
            init,
            site: (self.module, fn_arg.pos),
        };
        Ok(TExpr { kind, ty: Ty::Task(Box::new(result)) })
    }

    /// A `bit` modul: bitműveletek 64 bites egészeken.
    fn bit(&mut self, name: &str, args: &[Arg], full: &str, pos: Pos) -> Result<TExpr> {
        let (params, ret, kind): (Vec<Ty>, Ty, Option<BitOp>) = match name {
            "szoveg" => (vec![Ty::Int, Ty::Int], Ty::Str, None),
            "ertek" => (vec![Ty::Str], Ty::hibas(Ty::Int), None),
            _ => {
                let (op, n) = crate::bitops::lookup(name)
                    .ok_or_else(|| CompileError::new(pos, format!("ismeretlen függvény: '{}'", full)))?;
                let ret = if op == BitOp::Van { Ty::Bool } else { Ty::Int };
                (vec![Ty::Int; n], ret, Some(op))
            }
        };
        if args.len() != params.len() {
            return Err(CompileError::new(
                pos,
                format!("a(z) '{}' {} argumentumot vár, de {} kapott", full, params.len(), args.len()),
            ));
        }
        let mut vals = Vec::new();
        for (a, ty) in args.iter().zip(&params) {
            let v = self.value_expect(&a.value, Some(ty))?;
            expect(&v, ty, a.value.pos)?;
            vals.push(v);
        }
        let kind = match kind {
            Some(op) => TExprKind::Bit(op, vals),
            None => {
                let func = if name == "szoveg" { "bit_szoveg" } else { "bit_ertek" };
                TExprKind::RtCall { func, args: vals, bits: 0 }
            }
        };
        Ok(TExpr { kind, ty: ret })
    }

    /// A `math` modul függvényei (az abs / min / max int-re és float-ra is működik).
    fn math(&mut self, name: &str, args: &[Arg], full: &str, pos: Pos) -> Result<TExpr> {
        let mut vals = Vec::new();
        for a in args {
            vals.push(self.value_expect(&a.value, None)?);
        }
        let tys: Vec<&Ty> = vals.iter().map(|v| &v.ty).collect();
        let (func, ret): (&'static str, Ty) = match (name, tys.as_slice()) {
            ("gyok", [Ty::Float]) => ("math_gyok", Ty::Float),
            ("sin", [Ty::Float]) => ("math_sin", Ty::Float),
            ("cos", [Ty::Float]) => ("math_cos", Ty::Float),
            ("tan", [Ty::Float]) => ("math_tan", Ty::Float),
            ("ln", [Ty::Float]) => ("math_ln", Ty::Float),
            ("exp", [Ty::Float]) => ("math_exp", Ty::Float),
            ("lefele", [Ty::Float]) => ("math_lefele", Ty::Float),
            ("felfele", [Ty::Float]) => ("math_felfele", Ty::Float),
            ("kerekit", [Ty::Float]) => ("math_kerekit", Ty::Float),
            ("hatvany", [Ty::Float, Ty::Float]) => ("math_hatvany", Ty::Float),
            ("abs", [Ty::Int]) => ("math_abs_int", Ty::Int),
            ("abs", [Ty::Float]) => ("math_abs_float", Ty::Float),
            ("min", [Ty::Int, Ty::Int]) => ("math_min_int", Ty::Int),
            ("max", [Ty::Int, Ty::Int]) => ("math_max_int", Ty::Int),
            ("min", [Ty::Float, Ty::Float]) => ("math_min_float", Ty::Float),
            ("max", [Ty::Float, Ty::Float]) => ("math_max_float", Ty::Float),
            ("veletlen", []) => ("math_veletlen", Ty::Float),
            ("veletlen_egesz", [Ty::Int, Ty::Int]) => ("math_veletlen_egesz", Ty::Int),
            _ => {
                let got: Vec<String> = tys.iter().map(|t| t.name()).collect();
                let sig = match name {
                    "hatvany" => "(float, float)",
                    "abs" => "(int) vagy (float)",
                    "min" | "max" => "(int, int) vagy (float, float)",
                    "veletlen" => "()",
                    "veletlen_egesz" => "(int, int)",
                    "PI" | "E" => return Err(CompileError::new(pos, format!("a(z) '{}' konstans, nem függvény", full))),
                    _ => "(float)",
                };
                return Err(CompileError::new(
                    pos,
                    format!("a(z) '{}' paraméterei: {}, de ezt kapta: ({})", full, sig, got.join(", ")),
                ));
            }
        };
        Ok(TExpr { kind: TExprKind::RtCall { func, args: vals, bits: 0 }, ty: ret })
    }

    /// `xs.each(f)`, `xs.map(f)`, `xs.filter(f)`, `xs.reduce(kezdo, f)`
    fn list_op(&mut self, op: ListOp, list: TExpr, elem: Ty, args: &[Arg], full: &str, pos: Pos) -> Result<TExpr> {
        let want = if matches!(op, ListOp::Reduce | ListOp::ParReduce) { 2 } else { 1 };
        if args.len() != want {
            return Err(CompileError::new(
                pos,
                format!("a(z) '{}' {} argumentumot vár, de {} kapott", full, want, args.len()),
            ));
        }
        let fn_arg = &args[want - 1].value;
        let shape_error = |got: &Ty, need: &str| {
            CompileError::new(fn_arg.pos, format!("a(z) '{}' ilyen függvényt vár: {}, de ez '{}'", full, need, got.name()))
        };
        let (init, expected, result_ty) = match op {
            ListOp::Each => (None, Ty::Fn(vec![elem.clone()], Box::new(Ty::Void)), Ty::Void),
            ListOp::Map | ListOp::ParMap => (None, Ty::Fn(vec![elem.clone()], Box::new(Ty::Unknown)), Ty::Unknown),
            ListOp::Filter | ListOp::ParFilter => (None, Ty::Fn(vec![elem.clone()], Box::new(Ty::Bool)), list.ty.clone()),
            ListOp::Reduce => {
                let init = self.value_expect(&args[0].value, None)?;
                let acc = init.ty.clone();
                (Some(init), Ty::Fn(vec![acc.clone(), elem.clone()], Box::new(acc.clone())), acc)
            }
            // a párhuzamos összesítés részeredményei is elemek: az akkumulátor az elem típusa
            ListOp::ParReduce => {
                let init = self.value_expect(&args[0].value, Some(&elem))?;
                expect(&init, &elem, args[0].value.pos)?;
                (Some(init), Ty::Fn(vec![elem.clone(), elem.clone()], Box::new(elem.clone())), elem.clone())
            }
        };
        let f = self.value_expect(fn_arg, Some(&expected))?;
        let Ty::Fn(params, ret) = &f.ty else {
            return Err(shape_error(&f.ty, &expected.name()));
        };
        let result_ty = match op {
            // az each bármilyen visszatérési értékű függvényt elfogad (az érték eldobódik)
            ListOp::Each if params.as_slice() == [elem.clone()] => result_ty,
            ListOp::Map | ListOp::ParMap if params.as_slice() == [elem.clone()] && **ret != Ty::Void => Ty::List(ret.clone()),
            ListOp::Filter | ListOp::Reduce | ListOp::ParFilter | ListOp::ParReduce if f.ty == expected => result_ty,
            ListOp::Map | ListOp::ParMap => return Err(shape_error(&f.ty, &format!("fn({}) -> T", elem.name()))),
            _ => return Err(shape_error(&f.ty, &expected.name())),
        };
        // a párhuzamosan futó függvény törzsét a képesség-ellenőrző vizsgálja: ehhez a szimbóluma kell
        if op.parhuzamos() && !matches!(f.kind, TExprKind::Closure { .. } | TExprKind::FnRef(_)) {
            return Err(CompileError::new(
                fn_arg.pos,
                format!("a(z) '{}' függvénye lambda vagy nevesített függvény lehet (nem változóban tárolt érték)", full),
            ));
        }
        Ok(TExpr {
            kind: TExprKind::ListOp {
                op,
                list: Box::new(list),
                func: Box::new(f),
                init: init.map(Box::new),
                site: (self.module, fn_arg.pos),
            },
            ty: result_ty,
        })
    }

    /// `Pont(x: 1.0, y: 2.0)` – minden mezőt pontosan egyszer, név szerint kell megadni.
    fn record_ctor(&mut self, id: RecordId, full: &str, args: &[Arg], pos: Pos) -> Result<TExpr> {
        let fields = self.program.records.borrow()[id].fields.clone();
        let mut ertekek = Vec::new();
        for a in args {
            let Some((name, npos)) = &a.name else {
                let names: Vec<String> = fields.iter().map(|(n, _)| format!("{}: ...", n)).collect();
                return Err(CompileError::new(
                    a.value.pos,
                    format!("a rekord mezőit név szerint add meg: {}({})", full, names.join(", ")),
                ));
            };
            let Some(idx) = fields.iter().position(|(n, _)| n == name) else {
                return Err(CompileError::new(*npos, format!("a(z) '{}' rekordnak nincs '{}' mezője", full, name)));
            };
            let v = self.value_expect(&a.value, Some(&fields[idx].1))?;
            ertekek.push((name.clone(), *npos, v, a.value.pos));
        }
        self.record_ctor_kesz(id, full, ertekek, pos)
    }

    /// Rekord a már kiértékelt mezőértékekből (név, a név helye, érték, az érték helye).
    fn record_ctor_kesz(&mut self, id: RecordId, full: &str, ertekek: Vec<(String, Pos, TExpr, Pos)>, pos: Pos) -> Result<TExpr> {
        let fields = self.program.records.borrow()[id].fields.clone();
        let mut values: Vec<Option<TExpr>> = vec![None; fields.len()];
        for (name, npos, v, vpos) in ertekek {
            let Some(idx) = fields.iter().position(|(n, _)| *n == name) else {
                return Err(CompileError::new(npos, format!("a(z) '{}' rekordnak nincs '{}' mezője", full, name)));
            };
            if values[idx].is_some() {
                return Err(CompileError::new(npos, format!("a(z) '{}' mező kétszer szerepel", name)));
            }
            expect(&v, &fields[idx].1, vpos)?;
            values[idx] = Some(v);
        }
        let missing: Vec<&str> = fields
            .iter()
            .zip(&values)
            .filter(|(_, v)| v.is_none())
            .map(|((n, _), _)| n.as_str())
            .collect();
        if !missing.is_empty() {
            return Err(CompileError::new(pos, format!("hiányzó mező(k): {}", missing.join(", "))));
        }
        let ty = Ty::Record(id, self.program.records.borrow()[id].name.clone());
        Ok(TExpr { kind: TExprKind::Record(id, values.into_iter().map(Option::unwrap).collect()), ty })
    }
}

/// Szerepel-e nyers mutató a típusban (a nyilvános felületen tilos).
fn tartalmaz_mutatot(t: &Ty) -> bool {
    match t {
        Ty::Mutato => true,
        Ty::List(x) | Ty::Task(x) => tartalmaz_mutatot(x),
        Ty::Fallible(x, e) => tartalmaz_mutatot(x) || tartalmaz_mutatot(e),
        Ty::Map(k, v) => tartalmaz_mutatot(k) || tartalmaz_mutatot(v),
        Ty::Fn(ps, r) => ps.iter().any(tartalmaz_mutatot) || tartalmaz_mutatot(r),
        _ => false,
    }
}

fn mutato_kifele(pos: Pos) -> CompileError {
    CompileError::new(
        pos,
        "nyers mutató nem lehet a nyilvános felület része: a 'pub' függvény és rekord kifelé biztonságos típusokat adjon (bajtok, string, számok)",
    )
}

/// Egy kifejezésként leírt típusnév (`csatorna[int]`, `csatorna[geo.Pont]`, `csatorna[[int]]`).
fn kifejezes_tipusa(e: &Expr) -> Option<TypeExpr> {
    let kind = match &e.kind {
        ExprKind::Name(n) => TypeExprKind::Named(vec![n.clone()]),
        ExprKind::Field(base, n) => match kifejezes_tipusa(base)?.kind {
            TypeExprKind::Named(mut p) => {
                p.push(n.clone());
                TypeExprKind::Named(p)
            }
            _ => return None,
        },
        ExprKind::List(xs) if xs.len() == 1 => TypeExprKind::List(Box::new(kifejezes_tipusa(&xs[0])?)),
        _ => return None,
    };
    Some(TypeExpr { kind, pos: e.pos })
}

fn int_expr(v: i64) -> TExpr {
    TExpr { kind: TExprKind::Int(v), ty: Ty::Int }
}

fn bpf_map_hiba(nev: &str) -> String {
    format!(
        "a(z) '{}' BPF-map: elérése m[k], m[k] = v, m.van(k), m.torol(k) és m.kulcsok() (más használat nem lehet)",
        nev
    )
}

/// A sched_ext (kísérleti) támogatott visszahívásai (a `struct sched_ext_ops` tagjai).
const SCX_VISSZAHIVASOK: &[&str] =
    &["select_cpu", "enqueue", "dequeue", "dispatch", "tick", "runnable", "running", "stopping", "quiescent", "init_task", "exit_task", "enable", "disable", "init", "exit"];

/// A BPF-környezet metódusai.
fn bpf_metodus<'a>(k: BpfKorny, recv: TExpr, name: &str, pos: Pos) -> Result<(Callee<'a>, String)> {
    let fix = |bits: u32, signed: bool| Ty::Fixed(FixInt { bits, signed });
    let (op, ret, mezo) = match (k, name) {
        (BpfKorny::Xdp, "hossz") => (BpfOp::Hossz, Ty::Int, false),
        (BpfKorny::Xdp, "felulet") => (BpfOp::Felulet, Ty::Int, false),
        (BpfKorny::Tracepoint, "u64") => (BpfOp::Mezo { bajt: 8, elojeles: false }, fix(64, false), true),
        (BpfKorny::Tracepoint, "u32") => (BpfOp::Mezo { bajt: 4, elojeles: false }, fix(32, false), true),
        (BpfKorny::Tracepoint, "i32") => (BpfOp::Mezo { bajt: 4, elojeles: true }, fix(32, true), true),
        (BpfKorny::Tracepoint, "u16") => (BpfOp::Mezo { bajt: 2, elojeles: false }, fix(16, false), true),
        (BpfKorny::Tracepoint, "u8") => (BpfOp::Mezo { bajt: 1, elojeles: false }, fix(8, false), true),
        (BpfKorny::Tracepoint, "i64") => (BpfOp::Mezo { bajt: 8, elojeles: true }, Ty::Int, true),
        (BpfKorny::Lsm, "arg") => (BpfOp::Arg(0), Ty::Fixed(FixInt { bits: 64, signed: false }), true),
        (BpfKorny::Lsm, "utvonal") => (BpfOp::Utvonal(0), Ty::BpfUt, true),
        (BpfKorny::Utemezo, "arg") => (BpfOp::Arg(0), Ty::Fixed(FixInt { bits: 64, signed: false }), true),
        (BpfKorny::Utemezo, "globalis_sorba") => (BpfOp::ScxSorba { helyi: false }, Ty::Void, false),
        (BpfKorny::Utemezo, "helyi_sorba") => (BpfOp::ScxSorba { helyi: true }, Ty::Void, false),
        _ => {
            let van = match k {
                BpfKorny::Xdp => "hossz(), felulet(); a fejlécek: Rekord.olvas(cs, eltolas)",
                BpfKorny::Tracepoint => "u8(e), u16(e), u32(e), i32(e), u64(e), i64(e) – e a mező eltolása",
                BpfKorny::Lsm => "arg(i) – a horog i. argumentuma, utvonal(i) – az i. argumentum (struct file *) útvonala",
                BpfKorny::Utemezo => "arg(i) – a visszahívás i. argumentuma, globalis_sorba(), helyi_sorba() – az enqueue-ban",
            };
            return Err(CompileError::new(pos, format!("a(z) '{}' típusnak nincs '{}' metódusa (van: {})", k.nev(), name, van)));
        }
    };
    Ok((Callee::Bpf { op, recv, ret, mezo }, name.to_string()))
}

/// A packed record natív olvasója: `Nev.olvas(adat: bajtok, i: int) -> Nev!`. A mezők
/// hálózati (big-endian) bájtsorrendben, egymás után állnak; ha a rekord nem fér bele, hiba.
fn packed_olvaso(rec: &TRecord, rid: RecordId) -> TFunction {
    let local = |id: LocalId, ty: Ty| TExpr { kind: TExprKind::Local(id), ty };
    let adat = || local(0, Ty::Bajtok);
    let i = || local(1, Ty::Int);
    let bin = |op: BinOp, a: TExpr, b: TExpr, ty: Ty| TExpr { kind: TExprKind::Binary(op, Box::new(a), Box::new(b), 0), ty };
    let str_ = |s: &str| TExpr { kind: TExprKind::Str(s.into()), ty: Ty::Str };
    let szoveg = |e: TExpr| TExpr { kind: TExprKind::Cast(Box::new(e)), ty: Ty::Str };
    let hossz = || TExpr { kind: TExprKind::Len(Box::new(adat())), ty: Ty::Int };
    let meret = rec.meret() as i64;
    let rec_ty = Ty::Record(rid, rec.name.clone());
    let ret = Ty::hibas(rec_ty.clone());

    // i < 0 or i > len(adat) - meret
    let rossz = bin(
        BinOp::Or,
        bin(BinOp::Lt, i(), int_expr(0), Ty::Bool),
        bin(BinOp::Gt, i(), bin(BinOp::Sub, hossz(), int_expr(meret), Ty::Int), Ty::Bool),
        Ty::Bool,
    );
    let mut uzenet = str_(&format!("a(z) {} ({} bájt) nem fér el a bájtsorban a(z) ", rec.name, meret));
    uzenet = bin(BinOp::Add, uzenet, szoveg(i()), Ty::Str);
    uzenet = bin(BinOp::Add, uzenet, str_(". bájttól (a hossz: "), Ty::Str);
    uzenet = bin(BinOp::Add, uzenet, szoveg(hossz()), Ty::Str);
    uzenet = bin(BinOp::Add, uzenet, str_(")"), Ty::Str);
    let hiba = TStmt::Return(Some(TExpr { kind: TExprKind::MakeErr(Box::new(uzenet)), ty: ret.clone() }));

    let mut mezok = Vec::new();
    let mut eltolas = 0i64;
    for (_, t) in &rec.fields {
        let Ty::Fixed(f) = t else { unreachable!("a packed record mezője fix szélességű") };
        let hely = bin(BinOp::Add, i(), int_expr(eltolas), Ty::Int);
        let args = vec![adat(), hely, int_expr(f.bits as i64 / 8), int_expr(f.signed as i64)];
        mezok.push(TExpr { kind: TExprKind::RtCall { func: "bajtok_mezo", args, bits: 0 }, ty: t.clone() });
        eltolas += f.bits as i64 / 8;
    }
    let ertek = TExpr { kind: TExprKind::Record(rid, mezok), ty: rec_ty };
    let ok = TStmt::Return(Some(TExpr { kind: TExprKind::MakeOk(Some(Box::new(ertek))), ty: ret.clone() }));
    TFunction {
        symbol: format!("{}.olvas", rec.symbol),
        is_main: false,
        params: vec![0, 1],
        locals: vec![Local { name: "adat".into(), ty: Ty::Bajtok }, Local { name: "i".into(), ty: Ty::Int }],
        ret,
        body: vec![TStmt::If { branches: vec![(rossz, vec![hiba])], else_body: Vec::new() }, ok],
        is_async: false,
        env: None,
        bpf: None,
        csak_bpf: false,
    }
}

fn u8_ty() -> Ty {
    Ty::Fixed(FixInt { bits: 8, signed: false })
}

/// A bájtsor metódusai: (futtatókörnyezeti függvény, paraméterek, eredmény, kell-e a sorszám).
fn bajtok_method(name: &str) -> Option<(&'static str, Vec<Ty>, Ty, bool)> {
    let fix = |bits: u32| Ty::Fixed(FixInt { bits, signed: false });
    Some(match name {
        "szelet" => ("bajtok_szelet", vec![Ty::Int, Ty::Int], Ty::Bajtok, false),
        "szoveg" => ("bajtok_szoveg", vec![], Ty::hibas(Ty::Str), false),
        "lista" => ("bajtok_lista", vec![], Ty::List(Box::new(u8_ty())), false),
        "hex" => ("bajtok_hex", vec![], Ty::Str, false),
        "keres" => ("bajtok_keres", vec![Ty::Bajtok], Ty::Int, false),
        "u16_be" => ("bajtok_u16_be", vec![Ty::Int], fix(16), true),
        "u16_le" => ("bajtok_u16_le", vec![Ty::Int], fix(16), true),
        "u32_be" => ("bajtok_u32_be", vec![Ty::Int], fix(32), true),
        "u32_le" => ("bajtok_u32_le", vec![Ty::Int], fix(32), true),
        "u64_be" => ("bajtok_u64_be", vec![Ty::Int], fix(64), true),
        "u64_le" => ("bajtok_u64_le", vec![Ty::Int], fix(64), true),
        _ => return None,
    })
}

/// Teljesíti-e a típus a beépített megkötést.
fn megkotes_teljesul(megkotes: &str, t: &Ty) -> bool {
    match megkotes {
        "Szam" => szamtipus(t),
        "Rendezheto" => szamtipus(t) || *t == Ty::Str || *t == Ty::Atom,
        "Kulcs" => matches!(t, Ty::Int | Ty::Str | Ty::Bool | Ty::Fixed(_) | Ty::Atom),
        _ => false,
    }
}

/// A típusargumentumok a megkötéseik szerint (a hívás vagy a rekordtípus helyén jelezve).
fn megkotes_ellenoriz(tparams: &[String], megk: &[Option<(String, Pos)>], tys: &[Ty], nev: &str, pos: Pos) -> Result<()> {
    for ((t, m), ty) in tparams.iter().zip(megk).zip(tys) {
        let Some((m, _)) = m else { continue };
        if *ty != Ty::Unknown && !megkotes_teljesul(m, ty) {
            let leiras = crate::ast::MEGKOTESEK.iter().find(|(n, _)| n == m).map(|(_, l)| *l).unwrap_or("");
            return Err(CompileError::new(
                pos,
                format!("a(z) '{}' {} típusparaméterének megkötése {} ({}), de '{}' nem ilyen", nev, t, m, leiras, ty.name()),
            ));
        }
    }
    Ok(())
}

/// Számtípus-e (az aritmetika és az összehasonlítás ezekre megy).
fn szamtipus(t: &Ty) -> bool {
    matches!(t, Ty::Int | Ty::Float | Ty::Fixed(_) | Ty::F32)
}

/// A várt típus, ha az egy fix szélességű szám (vagy annak T!-ja): a literálok ezt veszik fel.
fn vart_szam(expected: Option<&Ty>) -> Option<Ty> {
    match expected? {
        t @ (Ty::Fixed(_) | Ty::F32) => Some(t.clone()),
        Ty::Fallible(inner, _) if matches!(**inner, Ty::Fixed(_) | Ty::F32) => Some(inner.as_ref().clone()),
        _ => None,
    }
}

/// Szám literál (az előjeles is): a másik operandus típusát veheti fel.
fn szam_literal(e: &Expr) -> bool {
    match &e.kind {
        ExprKind::Int(_) | ExprKind::Float(_) => true,
        ExprKind::Unary(UnOp::Neg, inner) => matches!(inner.kind, ExprKind::Int(_) | ExprKind::Float(_)),
        _ => false,
    }
}

/// Egész literál értéke: a 64 bitet kitöltő hexadecimális / bináris literál (pl. 0xFFFF_FFFF_FFFF_FFFF)
/// a lexerben negatív i64-ként jön; fix típusnál ennek előjel nélküli értéke számít.
fn literal_ertek(v: i64) -> i128 {
    if v < 0 { v as u64 as i128 } else { v as i128 }
}

fn tartomany_hiba(pos: Pos, ertek: i128, f: FixInt) -> CompileError {
    CompileError::new(
        pos,
        format!("a(z) {} nem fér el a(z) {} típusban (tartomány: {}..{})", ertek, f.name(), f.min(), f.max()),
    )
}

fn expect(v: &TExpr, want: &Ty, pos: Pos) -> Result<()> {
    if v.ty == *want {
        return Ok(());
    }
    let hint = match (&v.ty, want) {
        (Ty::Task(inner), w) if **inner == *w => " (az eredményhez: await ...)",
        (Ty::Int | Ty::Fixed(_), Ty::Fixed(_)) | (Ty::Fixed(_), Ty::Int) => " (átváltás kiírva, pl. u8(x) vagy int(x))",
        (Ty::Float, Ty::F32) => " (átváltás: f32(x))",
        (Ty::F32, Ty::Float) => " (átváltás: float(x))",
        (Ty::Fallible(inner, _), w) if **inner == *w => " (a hibát kezeld: try ... vagy ... else e => tartalék)",
        (Ty::Int, Ty::Float) => " (pl. 5.0 vagy float(x))",
        (Ty::Float, Ty::Int) => " (használd: int(x))",
        (_, Ty::Str) => " (használd: string(x))",
        _ => "",
    };
    Err(CompileError::new(
        pos,
        format!("típushiba: '{}' várt, de '{}' van{}", want.name(), v.ty.name(), hint),
    ))
}

/// Kétoperandusú művelet eredménytípusa, vagy `None`, ha a típusok nem megengedettek.
fn binary_type(op: BinOp, l: &Ty, r: &Ty) -> Option<Ty> {
    if l != r {
        return None;
    }
    match op {
        BinOp::Add if *l == Ty::Str => Some(Ty::Str),
        BinOp::Add if *l == Ty::Bajtok => Some(Ty::Bajtok),
        BinOp::Add | BinOp::Sub | BinOp::Mul | BinOp::Div | BinOp::Mod => szamtipus(l).then(|| l.clone()),
        BinOp::WrapAdd | BinOp::WrapSub | BinOp::WrapMul => matches!(l, Ty::Int | Ty::Fixed(_)).then(|| l.clone()),
        BinOp::Eq | BinOp::Ne => (!matches!(l, Ty::Fn(..) | Ty::Task(_) | Ty::Fallible(..))).then_some(Ty::Bool),
        BinOp::Lt | BinOp::Le | BinOp::Gt | BinOp::Ge => {
            (szamtipus(l) || *l == Ty::Str || *l == Ty::Atom).then_some(Ty::Bool)
        }
        BinOp::And | BinOp::Or => (*l == Ty::Bool).then_some(Ty::Bool),
    }
}

fn op_symbol(op: BinOp) -> &'static str {
    match op {
        BinOp::Add => "+",
        BinOp::Sub => "-",
        BinOp::Mul => "*",
        BinOp::Div => "/",
        BinOp::Mod => "%",
        BinOp::WrapAdd => "+%",
        BinOp::WrapSub => "-%",
        BinOp::WrapMul => "*%",
        BinOp::Eq => "==",
        BinOp::Ne => "!=",
        BinOp::Lt => "<",
        BinOp::Le => "<=",
        BinOp::Gt => ">",
        BinOp::Ge => ">=",
        BinOp::And => "and",
        BinOp::Or => "or",
    }
}

/// Konstans kifejezés kiszámítása (a típusellenőrzés után, így a típusok már helyesek).
fn fold(e: &TExpr) -> std::result::Result<ConstVal, String> {
    use ConstVal as C;
    Ok(match &e.kind {
        TExprKind::Int(v) => match &e.ty {
            Ty::Fixed(f) => C::Fixed(*v, *f),
            _ => C::Int(*v),
        },
        TExprKind::Float(v) if e.ty == Ty::F32 => C::F32(*v),
        TExprKind::Float(v) => C::Float(*v),
        TExprKind::Bool(v) => C::Bool(*v),
        TExprKind::Str(v) => C::Str(v.clone()),
        TExprKind::Static(v) => v.clone(),
        TExprKind::FnRef(sym) => C::Func(sym.clone(), e.ty.clone()),
        TExprKind::List(items) => {
            let Ty::List(elem) = &e.ty else { unreachable!() };
            C::List(elem.as_ref().clone(), items.iter().map(fold).collect::<std::result::Result<_, _>>()?)
        }
        TExprKind::Map(entries) if entries.is_empty() => {
            let Ty::Map(k, v) = &e.ty else { unreachable!() };
            C::EmptyMap(k.as_ref().clone(), v.as_ref().clone())
        }
        TExprKind::Record(_, fields) => {
            C::Record(e.ty.clone(), fields.iter().map(fold).collect::<std::result::Result<_, _>>()?)
        }
        TExprKind::Unary(op, inner) => match (op, fold(inner)?) {
            (UnOp::Neg, C::Int(v)) => C::Int(v.checked_neg().ok_or("túlcsordulás")?),
            (UnOp::Neg, C::Float(v)) => C::Float(-v),
            (UnOp::Neg, C::F32(v)) => C::F32(-v),
            (UnOp::Neg, C::Fixed(v, f)) if f.fits(-(f.ertek(v) as i128)) => C::Fixed(-v, f),
            (UnOp::Neg, C::Fixed(..)) => return Err("túlcsordulás".into()),
            (UnOp::Not, C::Bool(v)) => C::Bool(!v),
            _ => unreachable!(),
        },
        TExprKind::Binary(op, l, r, _) => {
            let (l, r) = (fold(l)?, fold(r)?);
            if let (C::Fixed(a, f), C::Fixed(b, _)) = (&l, &r) {
                return fold_fix(*op, f.ertek(*a), f.ertek(*b), *f);
            }
            if let (C::F32(a), C::F32(b)) = (&l, &r) {
                let k = |v: f64| C::F32(v as f32 as f64);
                return Ok(match op {
                    BinOp::Add => k(a + b),
                    BinOp::Sub => k(a - b),
                    BinOp::Mul => k(a * b),
                    BinOp::Div => k(a / b),
                    BinOp::Mod => k(a % b),
                    BinOp::Eq => C::Bool(a == b),
                    BinOp::Ne => C::Bool(a != b),
                    op => C::Bool(a.partial_cmp(b).is_some_and(|o| compare(*op, o))),
                });
            }
            match (op, l, r) {
                (BinOp::WrapAdd, C::Int(a), C::Int(b)) => C::Int(a.wrapping_add(b)),
                (BinOp::WrapSub, C::Int(a), C::Int(b)) => C::Int(a.wrapping_sub(b)),
                (BinOp::WrapMul, C::Int(a), C::Int(b)) => C::Int(a.wrapping_mul(b)),
                (BinOp::Add, C::Int(a), C::Int(b)) => C::Int(a.checked_add(b).ok_or("túlcsordulás")?),
                (BinOp::Sub, C::Int(a), C::Int(b)) => C::Int(a.checked_sub(b).ok_or("túlcsordulás")?),
                (BinOp::Mul, C::Int(a), C::Int(b)) => C::Int(a.checked_mul(b).ok_or("túlcsordulás")?),
                (BinOp::Div | BinOp::Mod, C::Int(_), C::Int(0)) => return Err("osztás nullával".into()),
                (BinOp::Div, C::Int(a), C::Int(b)) => C::Int(a.checked_div(b).ok_or("túlcsordulás")?),
                (BinOp::Mod, C::Int(a), C::Int(b)) => C::Int(a.checked_rem(b).ok_or("túlcsordulás")?),
                (BinOp::Add, C::Float(a), C::Float(b)) => C::Float(a + b),
                (BinOp::Sub, C::Float(a), C::Float(b)) => C::Float(a - b),
                (BinOp::Mul, C::Float(a), C::Float(b)) => C::Float(a * b),
                (BinOp::Div, C::Float(a), C::Float(b)) => C::Float(a / b),
                (BinOp::Mod, C::Float(a), C::Float(b)) => C::Float(a % b),
                (BinOp::Add, C::Str(a), C::Str(b)) => C::Str(a + &b),
                (BinOp::And, C::Bool(a), C::Bool(b)) => C::Bool(a && b),
                (BinOp::Or, C::Bool(a), C::Bool(b)) => C::Bool(a || b),
                (BinOp::Eq, a, b) => C::Bool(a == b),
                (BinOp::Ne, a, b) => C::Bool(a != b),
                (op, C::Int(a), C::Int(b)) => C::Bool(compare(*op, a.cmp(&b))),
                (op, C::Float(a), C::Float(b)) => match a.partial_cmp(&b) {
                    Some(ord) => C::Bool(compare(*op, ord)),
                    None => C::Bool(false), // NaN: minden rendezési összehasonlítás hamis
                },
                _ => unreachable!(),
            }
        }
        TExprKind::Atvalt(inner, _) => {
            enum Sz {
                E(i128),
                F(f64),
            }
            let sz = match fold(inner)? {
                C::Int(v) => Sz::E(v as i128),
                C::Fixed(v, f) => Sz::E(f.ertek(v)),
                C::Float(v) | C::F32(v) => Sz::F(v),
                _ => unreachable!(),
            };
            let nem_fer = |x: String, t: &Ty| Err(format!("átváltás: {} nem fér el a(z) {} típusban", x, t.name()));
            // lebegőpontosból egészbe: nulla felé csonkítva
            let egesz = |x: f64| -> Option<i128> { x.is_finite().then(|| x.trunc() as i128) };
            match (&e.ty, sz) {
                (Ty::Fixed(f), Sz::E(x)) if f.fits(x) => C::Fixed(f.tarolt(x), *f),
                (Ty::Fixed(f), Sz::F(x)) if egesz(x).is_some_and(|v| f.fits(v)) => C::Fixed(f.tarolt(x.trunc() as i128), *f),
                (Ty::Int, Sz::E(x)) if i64::try_from(x).is_ok() => C::Int(x as i64),
                (Ty::Int, Sz::F(x)) if egesz(x).is_some_and(|v| i64::try_from(v).is_ok()) => C::Int(x.trunc() as i64),
                (Ty::Float, Sz::E(x)) => C::Float(x as f64),
                (Ty::Float, Sz::F(x)) => C::Float(x),
                (Ty::F32, Sz::E(x)) => C::F32(x as f64 as f32 as f64),
                (Ty::F32, Sz::F(x)) => C::F32(x as f32 as f64),
                (t, Sz::E(x)) => return nem_fer(x.to_string(), t),
                (t, Sz::F(x)) => return nem_fer(x.to_string(), t),
            }
        }
        TExprKind::Cast(inner) => match (fold(inner)?, &e.ty) {
            (C::Float(v), Ty::Int) => C::Int(v as i64),
            (C::Int(v), Ty::Float) => C::Float(v as f64),
            (C::Bool(v), Ty::Int) => C::Int(v as i64),
            (_, Ty::Str) => return Err("string(...) konstans kifejezésben még nem támogatott".into()),
            _ => unreachable!(),
        },
        _ => return Err("nem számolható ki fordításkor".into()),
    })
}

/// Fix szélességű egészek konstans művelete (a túlcsordulás itt fordítási hiba).
fn fold_fix(op: BinOp, a: i128, b: i128, f: FixInt) -> std::result::Result<ConstVal, String> {
    let m = 1i128 << f.bits;
    let korbe = |v: i128| {
        let mut x = v.rem_euclid(m);
        if f.signed && x > f.max() {
            x -= m;
        }
        ConstVal::Fixed(f.tarolt(x), f)
    };
    let ellenoriz = |v: i128| {
        if f.fits(v) {
            Ok(ConstVal::Fixed(f.tarolt(v), f))
        } else {
            Err(format!("túlcsordulás: {} nem fér el a(z) {} típusban", v, f.name()))
        }
    };
    Ok(match op {
        BinOp::Add => ellenoriz(a + b)?,
        BinOp::Sub => ellenoriz(a - b)?,
        BinOp::Mul => ellenoriz(a * b)?,
        BinOp::WrapAdd => korbe(a + b),
        BinOp::WrapSub => korbe(a - b),
        BinOp::WrapMul => korbe(a * b),
        BinOp::Div | BinOp::Mod if b == 0 => return Err("osztás nullával".into()),
        BinOp::Div => ellenoriz(a / b)?,
        BinOp::Mod => ellenoriz(a % b)?,
        BinOp::Eq => ConstVal::Bool(a == b),
        BinOp::Ne => ConstVal::Bool(a != b),
        op => ConstVal::Bool(compare(op, a.cmp(&b))),
    })
}

fn compare(op: BinOp, ord: std::cmp::Ordering) -> bool {
    use std::cmp::Ordering::*;
    match op {
        BinOp::Lt => ord == Less,
        BinOp::Le => ord != Greater,
        BinOp::Gt => ord == Greater,
        BinOp::Ge => ord != Less,
        _ => unreachable!(),
    }
}

/// Igaz, ha a blokk minden végrehajtási útja `return`-nel ér véget
/// (vagy olyan végtelen ciklussal, amiből nincs kilépés).
fn always_returns(stmts: &[Stmt]) -> bool {
    stmts.iter().any(|s| match &s.kind {
        StmtKind::Return(_) => true,
        StmtKind::If { branches, else_body: Some(e) } => {
            branches.iter().all(|(_, b)| always_returns(b)) && always_returns(e)
        }
        // végtelen ciklus, amiből nincs break
        StmtKind::While { cond, body } => cond.kind == ExprKind::Bool(true) && !contains_break(body),
        // a nem teljes match fordítási hiba, így ha minden ág visszatér, a match is
        StmtKind::Match { arms, .. } => !arms.is_empty() && arms.iter().all(|a| always_returns(&a.body)),
        _ => false,
    })
}

/// `return` a `!` (érték nélküli, hibát adható) függvény sikeres végével.
fn ok_return(ty: Ty) -> TStmt {
    let ok = TExpr { kind: TExprKind::MakeOk(None), ty };
    TStmt::Return(Some(ok))
}

/// A blokk végrehajtása nem folytatódik utána (return / break / continue).
fn diverges(stmts: &[Stmt]) -> bool {
    always_returns(stmts) || matches!(stmts.last().map(|s| &s.kind), Some(StmtKind::Break | StmtKind::Continue))
}

/// Van-e a blokkban (a beágyazott ciklusok nélkül) ebből a ciklusból kilépő break.
fn contains_break(stmts: &[Stmt]) -> bool {
    stmts.iter().any(|s| match &s.kind {
        StmtKind::Break => true,
        StmtKind::If { branches, else_body } => {
            branches.iter().any(|(_, b)| contains_break(b)) || else_body.as_deref().is_some_and(contains_break)
        }
        StmtKind::Match { arms, .. } => arms.iter().any(|a| contains_break(&a.body)),
        _ => false,
    })
}

#[cfg(test)]
pub mod tests {
    use super::*;
    use crate::{lexer::lex, parser::parse};
    use std::path::PathBuf;

    /// Modulok forrásból, függőségi sorrendben; az utolsó a belépő (`main`) modul.
    pub fn check_modules(mods: &[(&str, &str)]) -> std::result::Result<TProgram, (String, String)> {
        let mut sources = Vec::new();
        for (name, src) in mods {
            let ast = lex(src).and_then(parse).map_err(|e| (name.to_string(), e.msg))?;
            sources.push(SourceModule {
                name: name.to_string(),
                file: PathBuf::from(format!("{}.aur", name)),
                src: src.to_string(),
                ast,
            });
        }
        check(&sources).map_err(|e| (sources[e.module].name.clone(), e.err.msg))
    }

    fn check_src(src: &str) -> std::result::Result<TProgram, (String, String)> {
        check_modules(&[("main", src)])
    }

    fn err(src: &str) -> String {
        check_src(src).unwrap_err().1
    }

    fn ok(src: &str) {
        if let Err(e) = check_src(src) {
            panic!("{:?}", e);
        }
    }

    fn err_mods(mods: &[(&str, &str)]) -> (String, String) {
        check_modules(mods).unwrap_err()
    }

    #[test]
    fn infers_types() {
        let p = check_src("fn main()\n    a := 1\n    b := 2.5\n    c := a < 3\n    d := \"x\"\n    e := [1, 2]\n")
            .unwrap();
        let tys: Vec<Ty> = p.functions[0].locals.iter().map(|l| l.ty.clone()).collect();
        assert_eq!(tys, vec![Ty::Int, Ty::Float, Ty::Bool, Ty::Str, Ty::List(Box::new(Ty::Int))]);
    }

    #[test]
    fn annotation_must_match() {
        assert!(err("fn main()\n    x: float = 1\n").contains("'float' várt, de 'int'"));
        ok("fn main()\n    x: float = 1.0\n");
    }

    #[test]
    fn no_int_float_mixing() {
        assert!(err("fn main()\n    x := 1 + 2.0\n").contains("float(...)"));
        ok("fn main()\n    x := float(1) + 2.0\n    y := int(x)\n");
    }

    #[test]
    fn condition_must_be_bool() {
        assert!(err("fn main()\n    if 1\n        return\n").contains("'bool'"));
    }

    #[test]
    fn assign_requires_declaration() {
        assert!(err("fn main()\n    x = 1\n").contains("x := ..."));
    }

    #[test]
    fn redeclaration_is_error() {
        assert!(err("fn main()\n    x := 1\n    x := 2\n").contains("már deklarálva"));
        assert!(err("fn f(x: int)\n    x := 2\nfn main()\n    f(1)\n").contains("már deklarálva"));
    }

    #[test]
    fn assignment_keeps_type() {
        assert!(err("fn main()\n    x := 1\n    x = true\n").contains("'int' várt"));
    }

    #[test]
    fn block_scope() {
        let src = "fn main()\n    if true\n        y := 1\n    y = 2\n";
        assert!(err(src).contains("'y' nincs deklarálva"));
        ok("fn main()\n    if true\n        y := 1\n    else\n        y := 2.0\n");
    }

    #[test]
    fn missing_return() {
        let src = "fn f(a: bool) -> int\n    if a\n        return 1\nfn main()\n    f(true)\n";
        assert!(err(src).contains("nem minden ágon"));
        ok("fn f() -> int\n    while true\n        return 1\nfn main()\n    f()\n");
    }

    #[test]
    fn misc_errors() {
        assert!(err("fn f()\n    return\n").contains("main"));
        assert!(err("fn main()\n    x := y + 1\n").contains("'y'"));
        assert!(err("fn main()\n    io.print(1)\n").contains("ismeretlen"));
        assert!(err("use ido\nfn main()\n    ido.nincs()\n").contains("ismeretlen függvény"));
        assert!(err("fn f(a: int) -> int\n    return a\nfn main()\n    f(1, 2)\n").contains("1 argumentumot"));
        assert!(err("fn main()\n    x := \"a\" + 1\n").contains("string(x)"));
        assert!(err("fn main()\n    x := not 1\n").contains("not"));
        assert!(err("fn f()\n    return\nfn main()\n    x := f()\n").contains("nincs értéke"));
    }

    // ---- modulok ----

    const MATEK: &str = "pub const PI = 3.0 + 0.14159\nconst BELSO = 7\npub fn dupla(x: int) -> int\n    return x * 2\nfn rejtett() -> int\n    return BELSO\n";

    #[test]
    fn qualified_and_selected_imports() {
        let main = "use io\nuse matek (dupla)\nfn main()\n    io.print(matek.dupla(2) + dupla(3))\n    io.print(matek.PI)\n";
        let p = check_modules(&[("matek", MATEK), ("main", main)]).unwrap();
        let symbols: Vec<&str> = p.functions.iter().map(|f| f.symbol.as_str()).collect();
        assert_eq!(symbols, vec!["matek.dupla", "matek.rejtett", "main.main"]);
    }

    #[test]
    fn alias_import() {
        let main = "use matek as m\nfn main()\n    x := m.dupla(1)\n";
        assert!(check_modules(&[("matek", MATEK), ("main", main)]).is_ok());
    }

    #[test]
    fn private_items_are_hidden() {
        let main = "use matek\nfn main()\n    x := matek.rejtett()\n";
        let (m, msg) = err_mods(&[("matek", MATEK), ("main", main)]);
        assert_eq!(m, "main");
        assert!(msg.contains("privát"), "{}", msg);
        let main = "use matek (BELSO)\nfn main()\n    x := 1\n";
        assert!(err_mods(&[("matek", MATEK), ("main", main)]).1.contains("privát"));
    }

    #[test]
    fn missing_member() {
        let main = "use matek\nfn main()\n    x := matek.nincs\n";
        assert!(err_mods(&[("matek", MATEK), ("main", main)]).1.contains("nincs 'nincs'"));
    }

    #[test]
    fn constants_are_folded() {
        let p = check_src("use io\nconst N = 2 * 3 + 1\nconst K: float = float(N) / 2.0\nfn main()\n    io.print(K)\n")
            .unwrap();
        // a body[0] a forrássor jelölője
        let TStmt::Expr(TExpr { kind: TExprKind::Print(arg), .. }) = &p.functions[0].body[1] else {
            panic!()
        };
        assert_eq!(arg.kind, TExprKind::Float(3.5));
    }

    #[test]
    fn constant_errors() {
        assert!(err("const A = 1 / 0\nfn main()\n    x := 1\n").contains("osztás nullával"));
        assert!(err("const A = B\nconst B = 1\nfn main()\n    x := 1\n").contains("definíciója után"));
        assert!(err("fn f() -> int\n    return 1\nconst A = f()\nfn main()\n    x := 1\n").contains("függvényhívás"));
        assert!(err("const A = 1\nfn main()\n    A = 2\n").contains("konstans"));
    }

    #[test]
    fn module_state() {
        let szamlalo = "szam := 0\npub fn novel() -> int\n    szam = szam + 1\n    return szam\n";
        let main = "use szamlalo\nfn main()\n    x := szamlalo.novel()\n";
        let p = check_modules(&[("szamlalo", szamlalo), ("main", main)]).unwrap();
        assert_eq!(p.globals[0].symbol, "szamlalo.szam");
        let main = "use szamlalo\nfn main()\n    x := szamlalo.szam\n";
        assert!(err_mods(&[("szamlalo", szamlalo), ("main", main)]).1.contains("privát"));
        let bad = "fn f() -> int\n    return 1\nszam := f()\nfn main()\n    x := 1\n";
        assert!(err(bad).contains("függvényhívás"));
    }

    #[test]
    fn name_conflicts() {
        assert!(err("x := 1\nfn x()\n    return\nfn main()\n    y := 1\n").contains("már definiálva"));
        assert!(err("n := 1\nfn main()\n    n := 2\n").contains("modulszinten"));
        let main = "use matek (dupla)\nfn dupla()\n    return\nfn main()\n    y := 1\n";
        assert!(err_mods(&[("matek", MATEK), ("main", main)]).1.contains("importált"));
    }

    #[test]
    fn io_selected_print() {
        ok("use io (print)\nfn main()\n    print(1)\n");
        assert!(err("use io (olvas)\nfn main()\n    x := 1\n").contains("nincs 'olvas'"));
    }

    // ---- rekordok, listák, stringek ----

    const PONT: &str = "record Pont\n    x: float\n    y: float\n";

    #[test]
    fn record_construction_and_fields() {
        ok(&format!("{}fn main()\n    p := Pont(y: 2.0, x: 1.0)\n    p.x = p.y + 1.0\n    z: float = p.x\n", PONT));
        assert!(err(&format!("{}fn main()\n    p := Pont(x: 1.0)\n", PONT)).contains("hiányzó mező(k): y"));
        assert!(err(&format!("{}fn main()\n    p := Pont(1.0, 2.0)\n", PONT)).contains("név szerint"));
        assert!(err(&format!("{}fn main()\n    p := Pont(x: 1.0, y: 2.0, z: 3.0)\n", PONT)).contains("nincs 'z'"));
        assert!(err(&format!("{}fn main()\n    p := Pont(x: 1, y: 2.0)\n", PONT)).contains("'float' várt"));
        assert!(err(&format!("{}fn main()\n    p := Pont(x: 1.0, y: 2.0)\n    q := p.z\n", PONT)).contains("nincs 'z'"));
    }

    #[test]
    fn lists() {
        ok("fn main()\n    xs := [1, 2]\n    xs.push(3)\n    n := len(xs) + xs.len()\n    xs[0] = xs.pop()\n    ys: [[int]] = [[], [1]]\n");
        assert!(err("fn main()\n    xs := []\n").contains("üres lista"));
        assert!(err("fn main()\n    xs := [1, 2.0]\n").contains("'int' várt"));
        assert!(err("fn main()\n    xs := [1]\n    x := xs[1.0]\n").contains("'int' várt"));
        assert!(err("fn f() -> [int]\n    return [1]\nfn main()\n    f().push(1)\n").contains("változóban"));
        assert!(err("fn main()\n    x := 5\n    y := x[0]\n").contains("nem indexelhető"));
    }

    #[test]
    fn empty_list_from_context() {
        ok("fn f(xs: [string]) -> int\n    return len(xs)\nfn main()\n    n := f([])\n    ys: [float] = []\n    ys = []\n");
        ok(&format!("{}record Alak\n    pontok: [Pont]\nfn main()\n    a := Alak(pontok: [])\n    a.pontok.push(Pont(x: 0.0, y: 0.0))\n    a.pontok[0].x = 1.0\n", PONT));
    }

    #[test]
    fn strings() {
        ok("fn main()\n    s := \"a\" + string(1) + string(2.5) + string(true) + string([1])\n    n := len(s)\n");
    }

    #[test]
    fn ufcs() {
        let src = format!("{}fn hossz(p: Pont) -> float\n    return p.x\nfn main()\n    p := Pont(x: 3.0, y: 4.0)\n    a := p.hossz()\n    b := hossz(p)\n", PONT);
        ok(&src);
        assert!(err(&format!("{}fn main()\n    p := Pont(x: 3.0, y: 4.0)\n    a := p.nincs()\n", PONT)).contains("nincs 'nincs' függvény"));
    }

    #[test]
    fn ufcs_finds_type_module() {
        let geo = "pub record Pont\n    x: float\n    y: float\npub fn hossz(p: Pont) -> float\n    return p.x\nfn titok(p: Pont) -> float\n    return p.y\n";
        let main = "use geo\nfn main()\n    p := geo.Pont(x: 1.0, y: 2.0)\n    a := p.hossz()\n    q: geo.Pont = p\n";
        assert!(check_modules(&[("geo", geo), ("main", main)]).is_ok());
        let main = "use geo\nfn main()\n    p := geo.Pont(x: 1.0, y: 2.0)\n    a := p.titok()\n";
        assert!(err_mods(&[("geo", geo), ("main", main)]).1.contains("privát"));
    }

    #[test]
    fn record_types_across_modules() {
        let geo = "pub record Pont\n    x: float\n    y: float\nrecord Belso\n    a: int\n";
        let main = "use geo (Pont)\nfn kozep(a: Pont, b: Pont) -> Pont\n    return Pont(x: (a.x + b.x) / 2.0, y: (a.y + b.y) / 2.0)\nfn main()\n    p := kozep(Pont(x: 0.0, y: 0.0), geo.Pont(x: 2.0, y: 2.0))\n";
        assert!(check_modules(&[("geo", geo), ("main", main)]).is_ok());
        let main = "use geo\nfn main()\n    b := geo.Belso(a: 1)\n";
        assert!(err_mods(&[("geo", geo), ("main", main)]).1.contains("privát"));
    }

    #[test]
    fn static_constants() {
        let p = check_src(&format!("{}pub const ORIGO = Pont(x: 0.0, y: 0.0)\nnevek: [string] = []\nfn main()\n    nevek.push(\"a\")\n    p := ORIGO\n", PONT)).unwrap();
        assert!(matches!(&p.globals[0].init, ConstVal::List(Ty::Str, v) if v.is_empty()));
    }

    // ---- függvények értékként, lambdák ----

    #[test]
    fn lambda_infers_from_context() {
        ok("fn alk(f: fn(int) -> int) -> int\n    return f(1)\nfn main()\n    x := alk(n => n * 2)\n");
        ok("fn main()\n    xs := [1, 2]\n    ys := xs.map(x => string(x))\n    zs: [string] = ys\n");
        assert!(err("fn main()\n    f := x => x\n").contains("nem kikövetkeztethető"));
        assert!(err("fn alk(f: fn(int) -> int) -> int\n    return f(1)\nfn main()\n    x := alk(n => \"a\")\n").contains("'int' várt"));
        assert!(err("fn alk(f: fn(int) -> int) -> int\n    return f(1)\nfn main()\n    x := alk((a, b) => a)\n").contains("2 paramétere"));
    }

    #[test]
    fn captures_by_value() {
        let p = check_src("fn main()\n    n := 3\n    s := \"x\"\n    f := (x: int) => x * n\n    g := () => s\n").unwrap();
        let lambdas: Vec<&TFunction> = p.functions.iter().filter(|f| f.env.is_some()).collect();
        assert_eq!(lambdas.len(), 2);
        assert_eq!(lambdas[0].env.as_ref().unwrap().len(), 1);
        assert!(err("fn main()\n    n := 3\n    f := () =>\n        n = 4\n").contains("nem írható"));
        assert!(err("fn main()\n    xs := [1]\n    f := () =>\n        xs.push(2)\n").contains("változóban"));
    }

    #[test]
    fn nested_lambda_captures_through_parent() {
        let p = check_src("fn main()\n    a := 1\n    f := (b: int) => (c: int) => a + b + c\n").unwrap();
        let outer = p.functions.iter().find(|f| f.symbol == "main.main.lambda0").unwrap();
        // a külső lambda is elkapja 'a'-t, hogy a belsőnek tovább tudja adni
        assert_eq!(outer.env.as_ref().unwrap().len(), 1);
    }

    #[test]
    fn functions_as_values() {
        ok("fn d(x: int) -> int\n    return x * 2\nfn main()\n    f := d\n    g: fn(int) -> int = d\n    x := f(1) + g(2)\n");
        ok("fn d(x: int) -> int\n    return x * 2\nconst F = d\nfn main()\n    x := F(1)\n");
        assert!(err("fn main()\n    f := main\n").contains("main"));
        assert!(err("fn main()\n    x := 5\n    y := x(1)\n").contains("nem függvény"));
    }

    #[test]
    fn list_ops() {
        ok("fn main()\n    xs := [1, 2, 3]\n    xs.each(x => x + 1)\n    s := xs.reduce(0, (a, x) => a + x)\n    e := xs.filter(x => x > 1)\n    t := xs.reduce(\"\", (a, x) => a + string(x))\n");
        assert!(err("fn main()\n    xs := [1]\n    s := xs.reduce(0.0, (a, x) => a + x)\n").contains("'float'"));
    }

    #[test]
    fn block_lambda_return_inference() {
        ok("fn main()\n    f := (x: int) =>\n        if x > 0\n            return \"p\"\n        return \"n\"\n    s: string = f(1)\n");
        assert!(err("fn main()\n    f := (x: int) =>\n        if x > 0\n            return 1\n    y := f(1)\n").contains("nem minden ágon"));
    }

    #[test]
    fn record_field_function() {
        ok("record G\n    cb: fn(int) -> int\nfn main()\n    g := G(cb: x => x + 1)\n    y := g.cb(1)\n");
    }

    // ---- async ----

    #[test]
    fn async_calls_return_tasks() {
        let p = check_src("use ido\nasync fn f(x: int) -> string\n    await ido.var(x)\n    return \"k\"\nfn main()\n    t := f(1)\n    s: string = await t\n    u: Task[string] = f(2)\n    await ido.var(1)\n").unwrap();
        let main = p.functions.iter().find(|f| f.symbol == "main.main").unwrap();
        assert_eq!(main.locals[0].ty, Ty::Task(Box::new(Ty::Str)));
        assert!(p.functions.iter().find(|f| f.symbol == "main.f").unwrap().is_async);
    }

    #[test]
    fn await_rules() {
        assert!(err("use ido\nfn f()\n    await ido.var(1)\nfn main()\n    f()\n").contains("await csak"));
        assert!(err("use ido\nfn main()\n    f := () => await ido.var(1)\n").contains("await csak"));
        assert!(err("fn main()\n    x := await 5\n").contains("feladatot"));
        assert!(err("async fn g() -> int\n    return 1\nfn main()\n    x: int = g()\n").contains("await ..."));
        assert!(err("async fn main()\n    return\n").contains("async"));
        // az async függvény értékként: indító closure, a hívása Task-ot ad
        ok("async fn g() -> int\n    return 1\nfn main()\n    f := g\n    x := await f()\n");
        assert!(err("async fn g() -> int\n    return 1\nfn main()\n    b := g() == g()\n").contains("=="));
    }

    #[test]
    fn builtin_modules() {
        ok("use ido\nuse fajl\nuse io (sor)\nfn main()\n    ido.utana(10) =>\n        x := 1\n    k := ido.most()\n    s := try await fajl.olvas(\"a\")\n    try await fajl.ir(\"a\", s)\n    b := fajl.letezik(\"a\")\n    l := await sor()\n");
        ok("use rendszer\nfn main()\n    p := try rendszer.indit(\"mpv\", [\"a\"])\n    b := rendszer.fut(p)\n    c := rendszer.leallit(p)\n    k := try await rendszer.futtat(\"ls\", [])\n    s := try await rendszer.kimenet(\"echo\", [\"x\"])\n");
        ok("use ido (mind, var)\nasync fn f() -> int\n    await var(1)\n    return 1\nfn main()\n    xs: [int] = await mind([f(), f()])\n");
        assert!(err("use ido\nfn main()\n    x := ido.mind([1])\n").contains("[Task[T]]"));
        assert!(err("use ido\nfn main()\n    ido.utana(1, 2)\n").contains("'fn()' várt"));
    }

    // ---- ciklusok ----

    #[test]
    fn for_loops() {
        ok("fn main()\n    s := 0\n    for x in [1, 2]\n        s = s + x\n    for i, x in [\"a\"]\n        y: string = x\n        z: int = i\n    for i in 0..10\n        if i == 3\n            continue\n        if i == 5\n            break\n");
        assert!(err("fn main()\n    for x in 5\n        y := x\n").contains("listán"));
        assert!(err("fn main()\n    for i, j in 0..3\n        y := i\n").contains("egy ciklusváltozó"));
        assert!(err("fn main()\n    break\n").contains("cikluson belül"));
        assert!(err("fn main()\n    for x in [1]\n        y := 1\n    z := x\n").contains("'x'"));
        assert!(err("fn main()\n    for i in [1]\n        f := () =>\n            break\n").contains("cikluson belül"));
    }

    #[test]
    fn while_true_with_break_does_not_return() {
        assert!(err("fn f() -> int\n    while true\n        break\nfn main()\n    f()\n").contains("nem minden ágon"));
    }

    // ---- szabványos könyvtár ----

    #[test]
    fn string_and_list_methods() {
        ok("fn main()\n    s := \"árvíz\"\n    c: string = s[0]\n    n: int = s.bajtok() + len(s)\n    p: [string] = s.darabol(\"v\")\n    b: bool = s.tartalmaz(\"v\") and s < \"b\"\n    t: string = s.nagybetus().szelet(1, 3).csere(\"R\", \"r\")\n    for ch in s\n        u: string = ch\n");
        ok("fn main()\n    xs := [3, 1, 2]\n    ys: [int] = xs.rendez().megfordit().szelet(0, 2)\n    b: bool = xs.tartalmaz(2)\n    i: int = xs.keres(1)\n    xs.torol(0)\n    xs.beszur(0, 9)\n    s: string = [\"a\", \"b\"].osszefuz(\", \")\n");
        assert!(err("fn main()\n    s := \"a\"\n    s[0] = \"b\"\n").contains("nem módosítható"));
        assert!(err("fn main()\n    x := [1].osszefuz(\",\")\n").contains("stringlistán"));
        assert!(err("fn main()\n    x := [[1]].rendez()\n").contains("nem rendezhető"));
        assert!(err("fn main()\n    x := [1].tartalmaz(\"a\")\n").contains("'int' várt"));
    }

    #[test]
    fn math_module() {
        ok("use math (PI)\nfn main()\n    a: float = math.gyok(2.0) + math.sin(PI) + math.E\n    b: int = math.abs(-3) + math.max(1, 2)\n    c: float = math.abs(-1.5)\n    r: float = math.veletlen()\n    k: int = math.veletlen_egesz(0, 10)\n");
        assert!(err("use math\nfn main()\n    a := math.gyok(2)\n").contains("(float)"));
        assert!(err("use math\nfn main()\n    a := math.min(1, 2.0)\n").contains("(int, int) vagy"));
        assert!(err("use math\nfn main()\n    a := math.PI()\n").contains("konstans"));
    }

    // ---- hibakezelés ----

    #[test]
    fn fallible_values() {
        ok("fn szam(s: string) -> int!\n    if s == \"\"\n        return hiba(\"üres\")\n    n := try s.egesz()\n    return n * 2\nfn main()\n    a := szam(\"21\") else e => 0\n    b: int = try szam(\"1\")\n    c := szam(\"x\") else =>\n        return\n    szam(\"y\") else e => io_nelkul(e)\nfn io_nelkul(s: string)\n    return\n");
        ok("fn f() -> !\n    if 1 > 2\n        return hiba(\"x\")\nfn g() -> !\n    try f()\n    return\nfn main()\n    g() else e =>\n        x := e\n");
        ok("use fajl\nasync fn olvas(ut: string) -> string!\n    return try await fajl.olvas(ut)\nfn main()\n    s := await olvas(\"a\") else e => \"\"\n");
    }

    #[test]
    fn fallible_errors() {
        assert!(err("fn f() -> int!\n    return 1\nfn main()\n    f()\n").contains("kezeletlen"));
        assert!(err("fn f() -> int!\n    return 1\nfn main()\n    x: int = f()\n").contains("try"));
        assert!(err("fn f() -> int!\n    return 1\nfn g() -> int\n    return try f()\nfn main()\n    g()\n").contains("T! visszatérési"));
        assert!(err("fn f() -> int!\n    return 1\nfn main()\n    x := 1 + try f()\n").contains("legkülső"));
        assert!(err("fn main()\n    x := hiba(\"a\")\n").contains("T! típusú helyen"));
        assert!(err("fn f() -> int!\n    return 1\nfn main()\n    x := f() else e =>\n        y := 1\n").contains("else-blokk utolsó sora"));
        ok("fn f() -> int!\n    return 1\nfn main()\n    x := f() else e =>\n        y := 2\n        y * 3\n");
        assert!(err("fn main()\n    x := try 5\n").contains("hibát adható"));
        assert!(err("fn f() -> int!\n    return 1\nfn main()\n    b := f() == f()\n").contains("=="));
    }

    // ---- szótár ----

    #[test]
    fn maps() {
        ok("fn main()\n    m: {string: int} = {}\n    m[\"a\"] = 1\n    n := {\"x\": [1], \"y\": []}\n    n[\"x\"].push(2)\n    a: int = m[\"a\"] + len(m)\n    b: bool = m.van(\"b\")\n    c: int = m.kap(\"c\", 0)\n    ks: [string] = m.kulcsok()\n    vs: [int] = m.ertekek()\n    m.torol(\"a\")\n    for k in m\n        s: string = k\n    for k, v in n\n        l: [int] = v\n");
        ok("szamlalok: {string: int} = {}\nfn main()\n    szamlalok[\"x\"] = 1\n");
        assert!(err("fn main()\n    m := {}\n").contains("üres szótár"));
        assert!(err("fn main()\n    m: {[int]: int} = {}\n").contains("kulcsa"));
        assert!(err("fn main()\n    m := {1: \"a\"}\n    x := m[\"b\"]\n").contains("'int' várt"));
        assert!(err("fn main()\n    m := {1: \"a\", 2: 3}\n").contains("'string' várt"));
    }

    #[test]
    fn bit_module() {
        ok("use bit\nfn main()\n    a: int = bit.es(0xF0, 0b1010) + bit.kizaro(1, 3) + bit.nem(0)\n    b: int = bit.forgat_balra(0x81, 1, 8) + bit.szamol(255) + bit.maszk(4)\n    c: bool = bit.van(5, 0)\n    s: string = bit.szoveg(5, 8)\n    n := bit.ertek(\"1010\") else e => 0\n");
        assert!(err("use bit\nfn main()\n    a := bit.es(1)\n").contains("2 argumentumot"));
        assert!(err("use bit\nfn main()\n    a := bit.es(1.0, 2)\n").contains("'int' várt"));
        assert!(err("use bit\nfn main()\n    a := bit.nincs(1)\n").contains("ismeretlen"));
    }

    #[test]
    fn place_errors() {
        assert!(err("fn main()\n    1 = 2\n").contains("bal oldalán"));
        assert!(err(&format!("{}fn f() -> Pont\n    return Pont(x: 0.0, y: 0.0)\nfn main()\n    f().x = 1.0\n", PONT)).contains("bal oldalán"));
    }
}
