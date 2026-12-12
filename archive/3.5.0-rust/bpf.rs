//! BPF-cél: a `@bpf("…")` jelölésű függvényekből a kernelbe tölthető BPF-program készül.
//!
//! - `emit`: BPF-re szánt LLVM IR (`target triple = "bpf"`). Minden program egy saját szekcióba
//!   (`aurela/<n>`) kerül; az általa hívott Aurela-függvények mindig beágyazódnak (alwaysinline),
//!   így a szekció önálló. A BPF-mapek külső szimbólumok (`aur.map.<n>`): a lefordított kódban
//!   ezekre `ld_imm64` áthelyezés mutat, amelyet a betöltő a map fájlleírójára cserél.
//! - `objektum`: a clang által készített ELF-ből kiveszi a programok utasításait és a map-
//!   áthelyezéseket (libbpf nélkül).
//! - `tabla_ir`: a natív programba ágyazott leírás (utasítások, áthelyezések, mapek), ebből
//!   tölt be a futtatókörnyezet `bpf` rétege közvetlen `bpf()` rendszerhívással.
//!
//! Futásidejű hiba (túlcsordulás, osztás nullával, tartományon kívüli átváltás) a BPF-ben nem
//! állíthatja le a programot: a program megszakad, és a típusa szerinti „hiba” értéket adja
//! (XDP-nél `XDP_ABORTED`, amely a kernel `xdp:xdp_exception` nyomkövetési pontján látszik).
//! A belső függvények egy rejtett `hiba` jelzőn át jelzik a hibát a hívónak.

use std::cell::RefCell;
use std::collections::{HashMap, HashSet};
use std::fmt::Write as _;

use crate::gpu::visit_stmt;
use crate::tast::*;

// ---------------------------------------------------------------------------------------
// IR-kibocsátás
// ---------------------------------------------------------------------------------------

/// A kernel segédfüggvényeinek sorszámai (`enum bpf_func_id`).
const MAP_LOOKUP: i64 = 1;
const MAP_UPDATE: i64 = 2;
const MAP_DELETE: i64 = 3;
const KTIME_GET_NS: i64 = 5;
const GET_PRANDOM_U32: i64 = 7;
const GET_SMP_PROCESSOR_ID: i64 = 8;
const GET_CURRENT_PID_TGID: i64 = 14;
const GET_CURRENT_UID_GID: i64 = 15;
const RINGBUF_OUTPUT: i64 = 130;
/// a bpf_d_path puffere (bájt)
const UT_MERET: i64 = 256;

/// Kernelstruktúra mezőjének eltolása: a betöltő tölti ki a futó kernel BTF-jéből
/// (`aur.btf.<struktúra>.<mező>` szimbólumra mutató ld_imm64).
fn btf_mezo_symbol(strukt: &str, mezo: &str) -> String {
    format!("@\"aur.btf.{}.{}\"", strukt, mezo)
}

pub fn szekcio(index: usize) -> String {
    format!("aurela/{}", index)
}

fn find<'a>(p: &'a TProgram, symbol: &str) -> &'a TFunction {
    p.functions.iter().find(|f| f.symbol == symbol).expect("ismeretlen függvény")
}

fn fn_symbol(symbol: &str) -> String {
    format!("@\"b.{}\"", symbol)
}

fn map_symbol(index: usize) -> String {
    format!("@\"aur.map.{}\"", index)
}

/// Egy kulcs vagy érték mérete a mapben (bájt): int 8, u8 … u64 a szélessége, bool 1.
pub fn map_meret(t: &Ty) -> u32 {
    match t {
        Ty::Fixed(f) => f.bits / 8,
        Ty::Bool => 1,
        _ => 8,
    }
}

fn elojeles(t: &Ty) -> bool {
    matches!(t, Ty::Int) || matches!(t, Ty::Fixed(f) if f.signed)
}

// ---------------------------------------------------------------------------------------
// Hibakeresési információ: a clang ebből BTF-et és sortáblát (.BTF.ext) készít; a forrás
// szövege a metaadatba ágyazódik, így a kernel ellenőrzője a hibánál az Aurela-sort írja ki.
// ---------------------------------------------------------------------------------------

struct Dbg {
    /// a metaadat-csomópontok (`!N = …`)
    sorok: Vec<String>,
    cu: usize,
    fajlok: HashMap<String, usize>,
    helyek: HashMap<(usize, usize), usize>,
    long_t: usize,
    ptr_t: usize,
    ures_tipus: usize,
    belepo_tipus: usize,
}

/// Szöveg LLVM-metaadat literálként (a nem nyomtatható bájtok, az idézőjel és a backslash kódolva).
fn md_szoveg(s: &str) -> String {
    let mut ki = String::with_capacity(s.len() + 2);
    ki.push('"');
    for b in s.bytes() {
        if (0x20..0x7f).contains(&b) && b != b'"' && b != b'\\' {
            ki.push(b as char);
        } else {
            let _ = write!(ki, "\\{:02X}", b);
        }
    }
    ki.push('"');
    ki
}

impl Dbg {
    fn uj(p: &TProgram) -> Dbg {
        let mut d = Dbg {
            sorok: Vec::new(),
            cu: 0,
            fajlok: HashMap::new(),
            helyek: HashMap::new(),
            long_t: 0,
            ptr_t: 0,
            ures_tipus: 0,
            belepo_tipus: 0,
        };
        // a fordítási egység a belépő modul fájljával
        let elso = p.forrasok.last().map(|(n, _)| n.clone()).unwrap_or_default();
        let cu_fajl = d.fajl(p, &elso);
        d.cu = d.csomopont(format!(
            "distinct !DICompileUnit(language: DW_LANG_C99, file: !{cu_fajl}, producer: \"aurela\", isOptimized: true, runtimeVersion: 0, emissionKind: FullDebug)"
        ));
        d.long_t = d.csomopont("!DIBasicType(name: \"long\", size: 64, encoding: DW_ATE_signed)".into());
        d.ptr_t = d.csomopont("!DIDerivedType(tag: DW_TAG_pointer_type, baseType: null, size: 64)".into());
        d.ures_tipus = d.csomopont("!DISubroutineType(types: !{null})".into());
        let (l, pt) = (d.long_t, d.ptr_t);
        d.belepo_tipus = d.csomopont(format!("!DISubroutineType(types: !{{!{l}, !{pt}}})"));
        d
    }

    fn csomopont(&mut self, s: String) -> usize {
        self.sorok.push(s);
        self.sorok.len() - 1
    }

    /// a modul forrásfájlja (a szövegével együtt)
    fn fajl(&mut self, p: &TProgram, modul: &str) -> usize {
        if let Some(&i) = self.fajlok.get(modul) {
            return i;
        }
        let ut = p.forrasok.iter().find(|(n, _)| n == modul).map(|(_, f)| f.clone()).unwrap_or_default();
        let abs = std::fs::canonicalize(&ut).unwrap_or(ut.clone());
        let nev = abs.file_name().map(|x| x.to_string_lossy().into_owned()).unwrap_or_else(|| "?.aur".into());
        let konyvtar = abs.parent().map(|x| x.display().to_string()).unwrap_or_default();
        let forras = std::fs::read_to_string(&abs).unwrap_or_default();
        let i = self.csomopont(format!(
            "!DIFile(filename: {}, directory: {}, source: {})",
            md_szoveg(&nev),
            md_szoveg(&konyvtar),
            md_szoveg(&forras)
        ));
        self.fajlok.insert(modul.to_string(), i);
        i
    }

    fn alprogram(&mut self, p: &TProgram, symbol: &str, nev: &str, sor: usize, belepo: bool) -> usize {
        // a szimbólum modulja: a leghosszabb illeszkedő modulnév-előtag
        let modul = p
            .forrasok
            .iter()
            .map(|(n, _)| n.as_str())
            .filter(|n| symbol.starts_with(&format!("{}.", n)))
            .max_by_key(|n| n.len())
            .unwrap_or("main")
            .to_string();
        let f = self.fajl(p, &modul);
        let (tipus, jelzok) = if belepo {
            (self.belepo_tipus, "DISPFlagDefinition | DISPFlagOptimized")
        } else {
            (self.ures_tipus, "DISPFlagLocalToUnit | DISPFlagDefinition | DISPFlagOptimized")
        };
        let cu = self.cu;
        // a belépési pont paraméterének neve (a kernel a BTF-ben névtelen paramétert nem fogad el)
        let megtartott = if belepo {
            let sp = self.sorok.len() + 1;
            let pt = self.ptr_t;
            let v = self.csomopont(format!(
                "!DILocalVariable(name: \"ctx\", arg: 1, scope: !{sp}, file: !{f}, line: {sor}, type: !{pt})"
            ));
            format!(", retainedNodes: !{{!{v}}}")
        } else {
            String::new()
        };
        self.csomopont(format!(
            "distinct !DISubprogram(name: {}, scope: !{f}, file: !{f}, line: {sor}, type: !{tipus}, scopeLine: {sor}, flags: DIFlagPrototyped, spFlags: {jelzok}, unit: !{cu}{megtartott})",
            md_szoveg(nev)
        ))
    }

    fn hely(&mut self, sor: usize, scope: usize) -> usize {
        if let Some(&i) = self.helyek.get(&(sor, scope)) {
            return i;
        }
        let i = self.csomopont(format!("!DILocation(line: {sor}, column: 1, scope: !{scope})"));
        self.helyek.insert((sor, scope), i);
        i
    }

    fn kiir(&self, out: &mut String) {
        let n = self.sorok.len();
        let _ = writeln!(out, "\n!llvm.dbg.cu = !{{!{}}}", self.cu);
        let _ = writeln!(out, "!llvm.module.flags = !{{!{}, !{}}}", n, n + 1);
        for (i, s) in self.sorok.iter().enumerate() {
            let _ = writeln!(out, "!{i} = {s}");
        }
        let _ = writeln!(out, "!{} = !{{i32 2, !\"Debug Info Version\", i32 3}}", n);
        let _ = writeln!(out, "!{} = !{{i32 7, !\"Dwarf Version\", i32 5}}", n + 1);
    }
}

/// A függvény első forrássora (az első sorjelölő).
fn elso_sor(f: &TFunction) -> usize {
    f.body.iter().find_map(|s| if let TStmt::Sor(n) = s { Some(*n) } else { None }).unwrap_or(1)
}

pub fn emit(p: &TProgram) -> String {
    let dbg = RefCell::new(Dbg::uj(p));
    let mut out = String::new();
    out.push_str("; Aurela BPF-programok\n");
    out.push_str("target triple = \"bpf\"\n\n");
    for i in 0..p.bpf_mapok.len() {
        let _ = writeln!(out, "{} = external global i8", map_symbol(i));
    }
    let _ = writeln!(out, "{} = external global i8", btf_mezo_symbol("file", "f_path"));
    // kernelfüggvény (kfunc): a betöltő a futó kernel BTF-azonosítójával hívja
    let _ = writeln!(out, "declare i64 @\"aur.kfunc.bpf_path_d_path\"(ptr, ptr, i64)");
    let _ = writeln!(out, "declare i64 @\"aur.kfunc.scx_bpf_dsq_insert\"(ptr, i64, i64, i64)");
    out.push('\n');

    // a programokból elérhető függvények
    let mut emitted = HashSet::new();
    let mut functions = String::new();
    for prog in &p.bpf_programok {
        let mut work = vec![prog.func.clone()];
        while let Some(sym) = work.pop() {
            if !emitted.insert(sym.clone()) {
                continue;
            }
            let f = find(p, &sym);
            for s in &f.body {
                visit_stmt(s, &mut |e| {
                    if let TExprKind::Call { func, .. } = &e.kind {
                        work.push(func.clone());
                    }
                });
            }
            functions.push_str(&FnEmit::new(p, f, &dbg).emit());
            functions.push('\n');
        }
    }
    out.push_str(&functions);
    for (i, prog) in p.bpf_programok.iter().enumerate() {
        out.push_str(&belepo(p, i, prog, &mut dbg.borrow_mut()));
        out.push('\n');
    }
    out.push_str(deklaraciok());
    out.push_str(crate::bitops::CTPOP_DECL);
    out.push('\n');
    out.push_str("attributes #0 = { alwaysinline nounwind }\nattributes #1 = { nounwind }\n");
    dbg.borrow().kiir(&mut out);
    out
}

/// A program belépési pontja: a környezettel hívja az Aurela-függvényt, és a hibajelzőt vizsgálja.
fn belepo(p: &TProgram, index: usize, prog: &BpfProgram, dbg: &mut Dbg) -> String {
    let xdp = prog.tipus == "xdp";
    let sor = elso_sor(find(p, &prog.func));
    let sp = dbg.alprogram(p, &prog.func, &format!("aurela_prog_{index}"), sor, true);
    let hely = dbg.hely(sor, sp);
    let mut b = String::new();
    let _ = writeln!(
        b,
        "define i64 @\"aurela_prog_{index}\"(ptr %ctx) #1 section \"{}\" !dbg !{sp} {{\nentry:",
        szekcio(index)
    );
    b.push_str("  %hiba = alloca i8\n  store i8 0, ptr %hiba\n");
    let _ = writeln!(b, "  %r = call i64 {}(ptr %hiba, ptr %ctx), !dbg !{hely}", fn_symbol(&prog.func));
    b.push_str("  %h = load i8, ptr %hiba\n  %rossz = icmp ne i8 %h, 0\n");
    b.push_str("  br i1 %rossz, label %megszakit, label %kesz\nmegszakit:\n  ret i64 0\nkesz:\n");
    if prog.tipus.starts_with("lsm/") {
        // megfigyelő mód: az LSM-program sosem tagad meg semmit (0 = engedélyezve)
        b.push_str("  ret i64 0\n}\n");
    } else if xdp {
        // az XDP-döntés 0 … 4 lehet; más érték: megszakítás (XDP_ABORTED)
        b.push_str("  %tul = icmp ugt i64 %r, 4\n  %d = select i1 %tul, i64 0, i64 %r\n  ret i64 %d\n}\n");
    } else {
        b.push_str("  ret i64 %r\n}\n");
    }
    b
}

/// Érték LLVM-típusa a BPF-kódban.
fn ll(p: &TProgram, t: &Ty) -> String {
    match t {
        Ty::Int | Ty::Fixed(_) => "i64".into(),
        Ty::Bool => "i1".into(),
        Ty::Void => "void".into(),
        Ty::BpfKorny(_) => "ptr".into(),
        Ty::BpfUt => "{ ptr, i64 }".into(),
        Ty::Record(id, _) if p.records[*id].packed => {
            let n = p.records[*id].fields.len();
            format!("{{ {} }}", vec!["i64"; n].join(", "))
        }
        other => unreachable!("a képesség-ellenőrző kiszűri: {:?}", other),
    }
}

/// Nulla érték egy típushoz (a hibaágon visszaadott, nem használt eredmény).
fn nulla(t: &Ty) -> &'static str {
    match t {
        Ty::Int | Ty::Fixed(_) => "0",
        Ty::Bool => "false",
        Ty::BpfKorny(_) => "null",
        _ => "zeroinitializer",
    }
}

struct FnEmit<'a> {
    p: &'a TProgram,
    f: &'a TFunction,
    dbg: &'a RefCell<Dbg>,
    /// a függvény DISubprogram-ja és az aktuális forrássor
    scope: usize,
    sor: usize,
    body: String,
    allocas: String,
    slots: Vec<String>,
    tmp: usize,
    label: usize,
    current: String,
    terminated: bool,
    loops: Vec<(String, String)>,
}

impl<'a> FnEmit<'a> {
    fn new(p: &'a TProgram, f: &'a TFunction, dbg: &'a RefCell<Dbg>) -> Self {
        let sor = elso_sor(f);
        let nev = f.symbol.rsplit('.').next().unwrap_or(&f.symbol).to_string();
        let scope = dbg.borrow_mut().alprogram(p, &f.symbol, &nev, sor, false);
        FnEmit {
            p,
            f,
            dbg,
            scope,
            sor,
            body: String::new(),
            allocas: String::new(),
            slots: Vec::new(),
            tmp: 0,
            label: 0,
            current: "entry".into(),
            terminated: false,
            loops: Vec::new(),
        }
    }

    fn emit(mut self) -> String {
        let f = self.f;
        let p = self.p;
        self.slots = (0..f.locals.len()).map(|i| format!("%v{}", i)).collect();
        let mut allocas = String::new();
        for (i, l) in f.locals.iter().enumerate() {
            let _ = writeln!(allocas, "  %v{} = alloca {}", i, ll(p, &l.ty));
        }
        let mut params = vec!["ptr %hiba".to_string()];
        for &id in &f.params {
            let t = ll(p, &f.locals[id].ty);
            params.push(format!("{} %a{}", t, id));
            let _ = writeln!(allocas, "  store {} %a{}, ptr %v{}", t, id, id);
        }
        for s in &f.body {
            self.stmt(s);
        }
        if !self.terminated {
            if f.ret == Ty::Void {
                self.term("ret void");
            } else {
                self.term("unreachable");
            }
        }
        format!(
            "define internal {} {}({}) #0 !dbg !{} {{\nentry:\n{}{}{}}}\n",
            ll(p, &f.ret),
            fn_symbol(&f.symbol),
            params.join(", "),
            self.scope,
            allocas,
            self.allocas,
            self.body
        )
    }

    fn t(&mut self) -> String {
        self.tmp += 1;
        format!("%t{}", self.tmp)
    }

    fn lab(&mut self, base: &str) -> String {
        self.label += 1;
        format!("{}.{}", base, self.label)
    }

    fn line(&mut self, s: &str) {
        let hely = self.dbg.borrow_mut().hely(self.sor, self.scope);
        self.body.push_str("  ");
        self.body.push_str(s);
        let _ = writeln!(self.body, ", !dbg !{}", hely);
    }

    fn val(&mut self, instr: &str) -> String {
        let t = self.t();
        self.line(&format!("{} = {}", t, instr));
        t
    }

    fn term(&mut self, s: &str) {
        self.line(s);
        self.terminated = true;
    }

    fn block_start(&mut self, l: &str) {
        let _ = writeln!(self.body, "{}:", l);
        self.current = l.to_string();
        self.terminated = false;
    }

    /// Veremhely a belépő blokkban (a kulcsoknak, értékeknek, ideiglenes rekordoknak).
    fn alloca(&mut self, ty: &str) -> String {
        let t = self.t();
        let _ = writeln!(self.allocas, "  {} = alloca {}", t, ty);
        t
    }

    /// Futásidejű hiba, ha `cond` igaz: a hibajelző beállítása és visszatérés.
    fn hiba_ha(&mut self, cond: &str) {
        let rossz = self.lab("hiba");
        let jo = self.lab("ok");
        self.term(&format!("br i1 {}, label %{}, label %{}", cond, rossz, jo));
        self.block_start(&rossz);
        self.line("store i8 1, ptr %hiba");
        let ret = self.f.ret.clone();
        if ret == Ty::Void {
            self.term("ret void");
        } else {
            let t = ll(self.p, &ret);
            self.term(&format!("ret {} {}", t, nulla(&ret)));
        }
        self.block_start(&jo);
    }

    fn stmt(&mut self, s: &TStmt) {
        if let TStmt::Sor(sor) = s {
            self.sor = *sor;
            return;
        }
        if self.terminated {
            let l = self.lab("dead");
            self.block_start(&l);
        }
        match s {
            TStmt::Sor(_) => unreachable!(),
            TStmt::Atiranyit { .. } => unreachable!("átirányítás a BPF-ben (a képesség-ellenőrző kiszűri)"),
            TStmt::Store(place, v) => {
                let x = self.expr(v);
                let Root::Local(id) = place.root else { unreachable!("modulváltozó a BPF-ben") };
                assert!(place.path.is_empty(), "mezőírás a BPF-ben (a képesség-ellenőrző kiszűri)");
                let slot = self.slots[id].clone();
                let t = ll(self.p, &v.ty);
                self.line(&format!("store {} {}, ptr {}", t, x, slot));
            }
            TStmt::Expr(e) => {
                self.expr(e);
            }
            TStmt::Return(None) => self.term("ret void"),
            TStmt::Return(Some(e)) => {
                let x = self.expr(e);
                let t = ll(self.p, &e.ty);
                self.term(&format!("ret {} {}", t, x));
            }
            TStmt::Break => {
                let (_, end) = self.loops.last().unwrap().clone();
                self.term(&format!("br label %{}", end));
            }
            TStmt::Continue => {
                let (cond, _) = self.loops.last().unwrap().clone();
                self.term(&format!("br label %{}", cond));
            }
            TStmt::While { cond, body } => {
                let c = self.lab("cond");
                let b = self.lab("body");
                let e = self.lab("end");
                self.term(&format!("br label %{}", c));
                self.block_start(&c);
                let x = self.expr(cond);
                self.term(&format!("br i1 {}, label %{}, label %{}", x, b, e));
                self.block_start(&b);
                self.loops.push((c.clone(), e.clone()));
                body.iter().for_each(|s| self.stmt(s));
                self.loops.pop();
                if !self.terminated {
                    self.term(&format!("br label %{}", c));
                }
                self.block_start(&e);
            }
            TStmt::If { branches, else_body } => {
                let end = self.lab("ifend");
                for (cond, body) in branches {
                    let then = self.lab("then");
                    let next = self.lab("next");
                    let x = self.expr(cond);
                    self.term(&format!("br i1 {}, label %{}, label %{}", x, then, next));
                    self.block_start(&then);
                    body.iter().for_each(|s| self.stmt(s));
                    if !self.terminated {
                        self.term(&format!("br label %{}", end));
                    }
                    self.block_start(&next);
                }
                else_body.iter().for_each(|s| self.stmt(s));
                if !self.terminated {
                    self.term(&format!("br label %{}", end));
                }
                self.block_start(&end);
            }
        }
    }

    fn expr(&mut self, e: &TExpr) -> String {
        match &e.kind {
            TExprKind::Int(v) => v.to_string(),
            TExprKind::Bool(v) => v.to_string(),
            TExprKind::Local(id) => {
                let slot = self.slots[*id].clone();
                let t = ll(self.p, &e.ty);
                self.val(&format!("load {}, ptr {}", t, slot))
            }
            TExprKind::Unary(op, x) => {
                let v = self.expr(x);
                match op {
                    UnOp::Neg => self.val(&format!("sub i64 0, {}", v)),
                    UnOp::Not => self.val(&format!("xor i1 {}, true", v)),
                }
            }
            TExprKind::Binary(op @ (BinOp::And | BinOp::Or), l, r, _) => {
                let lv = self.expr(l);
                let from_l = self.current.clone();
                let rhs = self.lab("rhs");
                let end = self.lab("lend");
                let (short, br) = if *op == BinOp::And {
                    ("false", format!("br i1 {}, label %{}, label %{}", lv, rhs, end))
                } else {
                    ("true", format!("br i1 {}, label %{}, label %{}", lv, end, rhs))
                };
                self.term(&br);
                self.block_start(&rhs);
                let rv = self.expr(r);
                let from_r = self.current.clone();
                self.term(&format!("br label %{}", end));
                self.block_start(&end);
                self.val(&format!("phi i1 [ {}, %{} ], [ {}, %{} ]", short, from_l, rv, from_r))
            }
            TExprKind::Binary(op, l, r, _) => {
                let a = self.expr(l);
                let b = self.expr(r);
                match &l.ty {
                    Ty::Int => self.int_binary(*op, &a, &b),
                    Ty::Fixed(f) => self.fix_binary(*op, *f, &a, &b),
                    Ty::Bool => {
                        let pred = if *op == BinOp::Eq { "eq" } else { "ne" };
                        self.val(&format!("icmp {} i1 {}, {}", pred, a, b))
                    }
                    other => unreachable!("BPF-ben nem támogatott operandus: {:?}", other),
                }
            }
            TExprKind::Cast(x) => {
                let v = self.expr(x);
                match (&x.ty, &e.ty) {
                    (Ty::Bool, Ty::Int) => self.val(&format!("zext i1 {} to i64", v)),
                    (a, b) if a == b => v,
                    other => unreachable!("BPF-ben nem támogatott átváltás: {:?}", other),
                }
            }
            TExprKind::Atvalt(x, _) => {
                let v = self.expr(x);
                self.atvalt(&v, &x.ty, &e.ty)
            }
            TExprKind::Call { func, args } => {
                let mut list = vec!["ptr %hiba".to_string()];
                for a in args {
                    let v = self.expr(a);
                    list.push(format!("{} {}", ll(self.p, &a.ty), v));
                }
                let t = ll(self.p, &e.ty);
                let call = format!("call {} {}({})", t, fn_symbol(func), list.join(", "));
                let r = if e.ty == Ty::Void {
                    self.line(&call);
                    String::new()
                } else {
                    self.val(&call)
                };
                // a hívott függvény hibája: továbbadjuk
                let h = self.val("load i8, ptr %hiba");
                let c = self.val(&format!("icmp ne i8 {}, 0", h));
                self.hiba_ha(&c);
                r
            }
            TExprKind::Field(x, idx) => {
                let v = self.expr(x);
                let t = ll(self.p, &x.ty);
                self.val(&format!("extractvalue {} {}, {}", t, v, idx))
            }
            TExprKind::Record(_, mezok) => {
                let t = ll(self.p, &e.ty);
                let mut acc = "undef".to_string();
                for (i, m) in mezok.iter().enumerate() {
                    let v = self.expr(m);
                    acc = self.val(&format!("insertvalue {} {}, i64 {}, {}", t, acc, v, i));
                }
                acc
            }
            TExprKind::Bit(op, args) => {
                let vals: Vec<String> = args.iter().map(|a| self.expr(a)).collect();
                let mut out = String::new();
                let mut n = self.tmp;
                let result = crate::bitops::emit(*op, &vals, &mut || {
                    n += 1;
                    format!("%t{}", n)
                }, &mut out);
                self.tmp = n;
                self.body.push_str(&out);
                result
            }
            TExprKind::RtCall { func, args, .. } => self.rt_call(func, args, &e.ty),
            TExprKind::Bpf(op, args) => self.bpf(*op, args, &e.ty),
            TExprKind::Else { value, handler, .. } => self.else_expr(value, handler, &e.ty),
            other => unreachable!("a képesség-ellenőrző kiszűri: {:?}", other),
        }
    }

    /// int (64 bites, előjeles) művelet: összeadás és szorzás körbefordul, mint a natív kódban;
    /// az osztás nullával és a MIN / -1 futásidejű hiba.
    fn int_binary(&mut self, op: BinOp, a: &str, b: &str) -> String {
        let pred = match op {
            BinOp::Eq => Some("eq"),
            BinOp::Ne => Some("ne"),
            BinOp::Lt => Some("slt"),
            BinOp::Le => Some("sle"),
            BinOp::Gt => Some("sgt"),
            BinOp::Ge => Some("sge"),
            _ => None,
        };
        if let Some(p) = pred {
            return self.val(&format!("icmp {} i64 {}, {}", p, a, b));
        }
        match op {
            BinOp::Add | BinOp::WrapAdd => self.val(&format!("add i64 {}, {}", a, b)),
            BinOp::Sub | BinOp::WrapSub => self.val(&format!("sub i64 {}, {}", a, b)),
            BinOp::Mul | BinOp::WrapMul => self.val(&format!("mul i64 {}, {}", a, b)),
            BinOp::Div | BinOp::Mod => {
                let nulla = self.val(&format!("icmp eq i64 {}, 0", b));
                self.hiba_ha(&nulla);
                let m1 = self.val(&format!("icmp eq i64 {}, -1", b));
                let min = self.val(&format!("icmp eq i64 {}, {}", a, i64::MIN));
                let tul = self.val(&format!("and i1 {}, {}", m1, min));
                if op == BinOp::Div {
                    self.hiba_ha(&tul);
                    self.elojeles_osztas(a, b, true)
                } else {
                    // MIN % -1 = 0
                    let r = self.elojeles_osztas(a, b, false);
                    self.val(&format!("select i1 {}, i64 0, i64 {}", tul, r))
                }
            }
            other => unreachable!("int művelet: {:?}", other),
        }
    }

    /// Előjeles osztás / maradék előjel nélküli osztással (a BPF v3 utasításkészletében nincs
    /// előjeles osztás): a hányados nulla felé kerekít, a maradék előjele az osztandóé.
    fn elojeles_osztas(&mut self, a: &str, b: &str, hanyados: bool) -> String {
        let na = self.val(&format!("icmp slt i64 {}, 0", a));
        let ma = self.val(&format!("sub i64 0, {}", a));
        let aa = self.val(&format!("select i1 {}, i64 {}, i64 {}", na, ma, a));
        let nb = self.val(&format!("icmp slt i64 {}, 0", b));
        let mb = self.val(&format!("sub i64 0, {}", b));
        let bb = self.val(&format!("select i1 {}, i64 {}, i64 {}", nb, mb, b));
        if hanyados {
            let q = self.val(&format!("udiv i64 {}, {}", aa, bb));
            let neg = self.val(&format!("xor i1 {}, {}", na, nb));
            let mq = self.val(&format!("sub i64 0, {}", q));
            self.val(&format!("select i1 {}, i64 {}, i64 {}", neg, mq, q))
        } else {
            let r = self.val(&format!("urem i64 {}, {}", aa, bb));
            let mr = self.val(&format!("sub i64 0, {}", r));
            self.val(&format!("select i1 {}, i64 {}, i64 {}", na, mr, r))
        }
    }

    /// Fix szélességű művelet a tárolt (normalizált, 64 bites) alakon: a túlcsordulás futásidejű hiba.
    fn fix_binary(&mut self, op: BinOp, f: FixInt, a: &str, b: &str) -> String {
        let pred = match (op, f.signed) {
            (BinOp::Eq, _) => Some("eq"),
            (BinOp::Ne, _) => Some("ne"),
            (BinOp::Lt, true) => Some("slt"),
            (BinOp::Le, true) => Some("sle"),
            (BinOp::Gt, true) => Some("sgt"),
            (BinOp::Ge, true) => Some("sge"),
            (BinOp::Lt, false) => Some("ult"),
            (BinOp::Le, false) => Some("ule"),
            (BinOp::Gt, false) => Some("ugt"),
            (BinOp::Ge, false) => Some("uge"),
            _ => None,
        };
        if let Some(p) = pred {
            return self.val(&format!("icmp {} i64 {}, {}", p, a, b));
        }
        match op {
            BinOp::WrapAdd | BinOp::WrapSub | BinOp::WrapMul => {
                let instr = match op {
                    BinOp::WrapAdd => "add",
                    BinOp::WrapSub => "sub",
                    _ => "mul",
                };
                let r = self.val(&format!("{} i64 {}, {}", instr, a, b));
                self.normalizal(f, &r)
            }
            BinOp::Add | BinOp::Sub | BinOp::Mul if f.bits == 64 => {
                // u64 (az i64 az int): túlcsordulás-vizsgálat előjel nélkül
                match op {
                    BinOp::Add => {
                        let r = self.val(&format!("add i64 {}, {}", a, b));
                        let tul = self.val(&format!("icmp ult i64 {}, {}", r, a));
                        self.hiba_ha(&tul);
                        r
                    }
                    BinOp::Sub => {
                        let tul = self.val(&format!("icmp ult i64 {}, {}", a, b));
                        self.hiba_ha(&tul);
                        self.val(&format!("sub i64 {}, {}", a, b))
                    }
                    _ => {
                        // a * b túlcsordul, ha a != 0 és (a * b) / a != b
                        let r = self.val(&format!("mul i64 {}, {}", a, b));
                        let nem0 = self.val(&format!("icmp ne i64 {}, 0", a));
                        let oszto = self.val(&format!("select i1 {}, i64 {}, i64 1", nem0, a));
                        let q = self.val(&format!("udiv i64 {}, {}", r, oszto));
                        let mas = self.val(&format!("icmp ne i64 {}, {}", q, b));
                        let tul = self.val(&format!("and i1 {}, {}", nem0, mas));
                        self.hiba_ha(&tul);
                        r
                    }
                }
            }
            BinOp::Add | BinOp::Sub | BinOp::Mul => {
                // legfeljebb 32 bites operandusok: a 64 bites eredmény pontos, csak a tartomány kérdés
                let instr = match op {
                    BinOp::Add => "add",
                    BinOp::Sub => "sub",
                    _ => "mul",
                };
                let r = self.val(&format!("{} i64 {}, {}", instr, a, b));
                self.tartomany(f, &r);
                r
            }
            BinOp::Div | BinOp::Mod => {
                let nulla = self.val(&format!("icmp eq i64 {}, 0", b));
                self.hiba_ha(&nulla);
                if f.signed {
                    let r = self.elojeles_osztas(a, b, op == BinOp::Div);
                    // MIN / -1 nem fér el (a maradék mindig elfér)
                    self.tartomany(f, &r);
                    r
                } else {
                    let instr = if op == BinOp::Div { "udiv" } else { "urem" };
                    self.val(&format!("{} i64 {}, {}", instr, a, b))
                }
            }
            other => unreachable!("{:?} fix típuson", other),
        }
    }

    /// Hiba, ha a (pontos) 64 bites érték nem fér el az f típusban.
    fn tartomany(&mut self, f: FixInt, r: &str) {
        let rossz = if f.signed {
            let kicsi = self.val(&format!("icmp slt i64 {}, {}", r, f.min()));
            let nagy = self.val(&format!("icmp sgt i64 {}, {}", r, f.max()));
            self.val(&format!("or i1 {}, {}", kicsi, nagy))
        } else {
            self.val(&format!("icmp ugt i64 {}, {}", r, f.max()))
        };
        self.hiba_ha(&rossz);
    }

    /// Körbeforduló eredmény a tárolt alakra: csonkítás, majd előjeles / nullás kiterjesztés.
    fn normalizal(&mut self, f: FixInt, r: &str) -> String {
        if f.bits == 64 {
            return r.to_string();
        }
        let t = f.ll();
        let sz = self.val(&format!("trunc i64 {} to {}", r, t));
        let ext = if f.signed { "sext" } else { "zext" };
        self.val(&format!("{} {} {} to i64", ext, t, sz))
    }

    /// Egész típusok közti átváltás tartomány-ellenőrzéssel (mint a natív kódban).
    fn atvalt(&mut self, v: &str, honnan: &Ty, hova: &Ty) -> String {
        let u64_ = |t: &Ty| matches!(t, Ty::Fixed(f) if !f.signed && f.bits == 64);
        let elojeles = |t: &Ty| matches!(t, Ty::Int) || matches!(t, Ty::Fixed(f) if f.signed);
        match hova {
            Ty::Int => {
                if u64_(honnan) {
                    let rossz = self.val(&format!("icmp slt i64 {}, 0", v));
                    self.hiba_ha(&rossz);
                }
            }
            Ty::Fixed(f) if f.bits == 64 => {
                if elojeles(honnan) {
                    let rossz = self.val(&format!("icmp slt i64 {}, 0", v));
                    self.hiba_ha(&rossz);
                }
            }
            Ty::Fixed(f) => {
                if u64_(honnan) {
                    let rossz = self.val(&format!("icmp ugt i64 {}, {}", v, f.max()));
                    self.hiba_ha(&rossz);
                } else {
                    self.tartomany(*f, v);
                }
            }
            other => unreachable!("BPF-ben nem támogatott átváltás: {:?}", other),
        }
        v.to_string()
    }

    fn rt_call(&mut self, func: &str, args: &[TExpr], ret: &Ty) -> String {
        match func {
            "math_abs_int" => {
                let v = self.expr(&args[0]);
                let neg = self.val(&format!("icmp slt i64 {}, 0", v));
                let m = self.val(&format!("sub i64 0, {}", v));
                self.val(&format!("select i1 {}, i64 {}, i64 {}", neg, m, v))
            }
            "math_min_int" | "math_max_int" => {
                let a = self.expr(&args[0]);
                let b = self.expr(&args[1]);
                let pred = if func == "math_min_int" { "slt" } else { "sgt" };
                let c = self.val(&format!("icmp {} i64 {}, {}", pred, a, b));
                self.val(&format!("select i1 {}, i64 {}, i64 {}", c, a, b))
            }
            "bpf_gyuru_kuld" => {
                // a rekord mezői nagy végű sorrendben a veremre, onnan a gyűrűpufferbe
                let TExprKind::Int(idx) = args[0].kind else { unreachable!("a map sorszáma állandó") };
                let rid = self.p.bpf_mapok[idx as usize].gyuru.expect("gyűrűpuffer");
                let rec = self.p.records[rid].clone();
                let ertek = self.expr(&args[1]);
                let rec_ll = ll(self.p, &args[1].ty);
                let meret = rec.meret();
                let buf = self.alloca(&format!("[{} x i8]", meret));
                let mut eltolas = 0u32;
                for (i, (_, t)) in rec.fields.iter().enumerate() {
                    let Ty::Fixed(f) = t else { unreachable!() };
                    let tt = f.ll();
                    let v = self.val(&format!("extractvalue {} {}, {}", rec_ll, ertek, i));
                    let mut x = if f.bits == 64 { v } else { self.val(&format!("trunc i64 {} to {}", v, tt)) };
                    if f.bits > 8 {
                        x = self.val(&format!("call {tt} @llvm.bswap.{tt}({tt} {x})"));
                    }
                    let hely = self.val(&format!("getelementptr i8, ptr {}, i64 {}", buf, eltolas));
                    self.line(&format!("store {} {}, ptr {}, align 1", tt, x, hely));
                    eltolas += f.bits / 8;
                }
                let map = map_symbol(idx as usize);
                self.line(&format!(
                    "call i64 inttoptr (i64 {RINGBUF_OUTPUT} to ptr)(ptr {map}, ptr {buf}, i64 {meret}, i64 0)"
                ));
                String::new()
            }
            "bpf_map_olvas" | "bpf_map_van" | "bpf_map_ir" | "bpf_map_torol" => {
                let TExprKind::Int(idx) = args[0].kind else { unreachable!("a map sorszáma állandó") };
                let idx = idx as usize;
                let m = &self.p.bpf_mapok[idx];
                let (kulcs_ty, ertek_ty) = (m.kulcs.clone(), m.ertek.clone());
                let map = map_symbol(idx);
                let key = self.expr(&args[1]);
                let kp = self.tarol(&key, &kulcs_ty);
                match func {
                    "bpf_map_ir" => {
                        let v = self.expr(&args[2]);
                        let vp = self.tarol(&v, &ertek_ty);
                        self.line(&format!(
                            "call i64 inttoptr (i64 {MAP_UPDATE} to ptr)(ptr {map}, ptr {kp}, ptr {vp}, i64 0)"
                        ));
                        String::new()
                    }
                    "bpf_map_torol" => {
                        self.line(&format!("call i64 inttoptr (i64 {MAP_DELETE} to ptr)(ptr {map}, ptr {kp})"));
                        String::new()
                    }
                    _ => {
                        let ptr = self.val(&format!("call ptr inttoptr (i64 {MAP_LOOKUP} to ptr)(ptr {map}, ptr {kp})"));
                        let van = self.val(&format!("icmp ne ptr {}, null", ptr));
                        if func == "bpf_map_van" {
                            return van;
                        }
                        // hiányzó kulcs: 0 (false)
                        let olvas = self.lab("map.olvas");
                        let vege = self.lab("map.vege");
                        let elotte = self.current.clone();
                        self.term(&format!("br i1 {}, label %{}, label %{}", van, olvas, vege));
                        self.block_start(&olvas);
                        let ertek = self.betolt(&ptr, &ertek_ty);
                        let honnan = self.current.clone();
                        self.term(&format!("br label %{}", vege));
                        self.block_start(&vege);
                        let t = ll(self.p, ret);
                        self.val(&format!("phi {} [ {}, %{} ], [ {}, %{} ]", t, nulla(ret), elotte, ertek, honnan))
                    }
                }
            }
            other => unreachable!("a képesség-ellenőrző kiszűri: {}", other),
        }
    }

    /// Érték veremre írása a map-hívásokhoz (a map kulcs- / értékméretében).
    fn tarol(&mut self, v: &str, t: &Ty) -> String {
        let bits = map_meret(t) * 8;
        let hely = self.alloca(&format!("i{}", bits));
        let x = match t {
            Ty::Bool => self.val(&format!("zext i1 {} to i8", v)),
            _ if bits == 64 => v.to_string(),
            _ => self.val(&format!("trunc i64 {} to i{}", v, bits)),
        };
        self.line(&format!("store i{} {}, ptr {}", bits, x, hely));
        hely
    }

    /// Érték olvasása a map által adott címről.
    fn betolt(&mut self, ptr: &str, t: &Ty) -> String {
        let bits = map_meret(t) * 8;
        let x = self.val(&format!("load i{}, ptr {}", bits, ptr));
        match t {
            Ty::Bool => self.val(&format!("icmp ne i8 {}, 0", x)),
            _ if bits == 64 => x,
            _ => {
                let ext = if elojeles(t) { "sext" } else { "zext" };
                self.val(&format!("{} i{} {} to i64", ext, bits, x))
            }
        }
    }

    /// A környezet egy 32 bites mezője (XDP: `struct xdp_md`) 64 bitre bővítve.
    fn ctx_u32(&mut self, ctx: &str, off: u32) -> String {
        let p = self.val(&format!("getelementptr i8, ptr {}, i64 {}", ctx, off));
        let x = self.val(&format!("load i32, ptr {}", p));
        self.val(&format!("zext i32 {} to i64", x))
    }

    fn bpf(&mut self, op: BpfOp, args: &[TExpr], ret: &Ty) -> String {
        let helper = |id: i64| format!("call i64 inttoptr (i64 {} to ptr)()", id);
        match op {
            BpfOp::Hossz => {
                let ctx = self.expr(&args[0]);
                let d = self.ctx_u32(&ctx, 0);
                let v = self.ctx_u32(&ctx, 4);
                self.val(&format!("sub i64 {}, {}", v, d))
            }
            BpfOp::Felulet => {
                let ctx = self.expr(&args[0]);
                self.ctx_u32(&ctx, 12)
            }
            BpfOp::Mezo { bajt, elojeles } => {
                let ctx = self.expr(&args[0]);
                let TExprKind::Int(off) = args[1].kind else { unreachable!("állandó eltolás") };
                let p = self.val(&format!("getelementptr i8, ptr {}, i64 {}", ctx, off));
                let bits = bajt * 8;
                let x = self.val(&format!("load volatile i{}, ptr {}, align {}", bits, p, bajt));
                if bits == 64 {
                    return x;
                }
                let ext = if elojeles { "sext" } else { "zext" };
                self.val(&format!("{} i{} {} to i64", ext, bits, x))
            }
            BpfOp::Pid => {
                let x = self.val(&helper(GET_CURRENT_PID_TGID));
                self.val(&format!("lshr i64 {}, 32", x))
            }
            BpfOp::Ido => self.val(&helper(KTIME_GET_NS)),
            BpfOp::Uid => {
                let x = self.val(&helper(GET_CURRENT_UID_GID));
                self.val(&format!("and i64 {}, 4294967295", x))
            }
            BpfOp::Arg(i) => {
                let ctx = self.expr(&args[0]);
                let p = self.val(&format!("getelementptr i8, ptr {}, i64 {}", ctx, i * 8));
                // a környezet mezője egyetlen, teljes szélességű olvasással (a kernel a darabolt olvasást elutasítja)
                self.val(&format!("load volatile i64, ptr {}, align 8", p))
            }
            BpfOp::ScxSorba { helyi } => {
                // enqueue(p, enq_flags): a feladat a sorba, az alapértelmezett időszelettel (20 ms);
                // SCX_DSQ_GLOBAL = 1<<63 | 1, SCX_DSQ_LOCAL = 1<<63 | 2
                let ctx = self.expr(&args[0]);
                let feladat = self.val(&format!("load volatile ptr, ptr {}, align 8", ctx));
                let p1 = self.val(&format!("getelementptr i8, ptr {}, i64 8", ctx));
                let jelzok = self.val(&format!("load volatile i64, ptr {}, align 8", p1));
                let sor: i64 = if helyi { i64::MIN + 2 } else { i64::MIN + 1 };
                self.val(&format!(
                    "call i64 @\"aur.kfunc.scx_bpf_dsq_insert\"(ptr {feladat}, i64 {sor}, i64 20000000, i64 {jelzok})"
                ));
                "0".to_string()
            }
            BpfOp::Utvonal(i) => {
                // &file->f_path (az eltolás a futó kernel BTF-jéből), majd bpf_d_path a veremre
                let ctx = self.expr(&args[0]);
                let p = self.val(&format!("getelementptr i8, ptr {}, i64 {}", ctx, i * 8));
                let fajl = self.val(&format!("load volatile ptr, ptr {}, align 8", p));
                let off = self.val(&format!("ptrtoint ptr {} to i64", btf_mezo_symbol("file", "f_path")));
                let ut = self.val(&format!("getelementptr i8, ptr {}, i64 {}", fajl, off));
                let buf = self.alloca(&format!("[{} x i8]", UT_MERET));
                let n = self.val(&format!("call i64 @\"aur.kfunc.bpf_path_d_path\"(ptr {ut}, ptr {buf}, i64 {UT_MERET})"));
                let a = self.val(&format!("insertvalue {{ ptr, i64 }} undef, ptr {}, 0", buf));
                self.val(&format!("insertvalue {{ ptr, i64 }} {}, i64 {}, 1", a, n))
            }
            BpfOp::UtVegzodik | BpfOp::UtKezdodik => {
                let ut = self.expr(&args[0]);
                let TExprKind::Str(minta) = &args[1].kind else { unreachable!("állandó minta") };
                let minta = minta.as_bytes().to_vec();
                let l = minta.len() as i64;
                let buf = self.val(&format!("extractvalue {{ ptr, i64 }} {}, 0", ut));
                let n = self.val(&format!("extractvalue {{ ptr, i64 }} {}, 1", ut));
                // n: a bpf_d_path eredménye (a záró nullával együtt); érvényes, ha l < n <= méret
                let eredmeny = self.alloca("i1");
                self.line(&format!("store i1 false, ptr {}", eredmeny));
                let vizsgal = self.lab("ut.vizsgal");
                let vege = self.lab("ut.vege");
                let nagy = self.val(&format!("icmp sgt i64 {}, {}", n, l));
                let kicsi = self.val(&format!("icmp sle i64 {}, {}", n, UT_MERET));
                let jo = self.val(&format!("and i1 {}, {}", nagy, kicsi));
                self.term(&format!("br i1 {}, label %{}, label %{}", jo, vizsgal, vege));
                self.block_start(&vizsgal);
                let kezd = if op == BpfOp::UtVegzodik { self.val(&format!("sub i64 {}, {}", n, l + 1)) } else { "0".to_string() };
                let mut egyezik = "true".to_string();
                for (i, c) in minta.iter().enumerate() {
                    let hely = self.val(&format!("add i64 {}, {}", kezd, i));
                    let p = self.val(&format!("getelementptr i8, ptr {}, i64 {}", buf, hely));
                    let b = self.val(&format!("load i8, ptr {}", p));
                    let e = self.val(&format!("icmp eq i8 {}, {}", b, *c as i8));
                    egyezik = self.val(&format!("and i1 {}, {}", egyezik, e));
                }
                self.line(&format!("store i1 {}, ptr {}", egyezik, eredmeny));
                self.term(&format!("br label %{}", vege));
                self.block_start(&vege);
                self.val(&format!("load i1, ptr {}", eredmeny))
            }
            BpfOp::Cpu => {
                let x = self.val(&helper(GET_SMP_PROCESSOR_ID));
                self.val(&format!("and i64 {}, 4294967295", x))
            }
            BpfOp::Veletlen => {
                let x = self.val(&helper(GET_PRANDOM_U32));
                self.val(&format!("and i64 {}, 4294967295", x))
            }
            BpfOp::Olvas(_) => unreachable!("a csomag olvasása csak else-ággal állhat ({:?})", ret),
        }
    }

    /// `kif else => kezelo`: a BPF-ben csak a csomagolvasás (`Rekord.olvas(cs, i)`) adhat hibát.
    fn else_expr(&mut self, value: &TExpr, handler: &ElseHandler, ty: &Ty) -> String {
        let TExprKind::Bpf(BpfOp::Olvas(rid), args) = &value.kind else {
            unreachable!("BPF-ben csak a csomagolvasás adhat hibát (a képesség-ellenőrző kiszűri)")
        };
        let rid = *rid;
        let rec_ty = Ty::Record(rid, self.p.records[rid].name.clone());
        let rec_ll = ll(self.p, &rec_ty);
        let eredmeny = if *ty == Ty::Void { None } else { Some(self.alloca(&ll(self.p, ty))) };
        let rossz = self.lab("olvas.hiba");
        let vege = self.lab("olvas.vege");

        // határellenőrzés a kernel ellenőrzője által elfogadott alakban:
        // adat + eltolás + méret > adat_vége → hiba
        let ctx = self.expr(&args[0]);
        let off = self.expr(&args[1]);
        let d32 = self.val(&format!("load i32, ptr {}", ctx));
        let ep = self.val(&format!("getelementptr i8, ptr {}, i64 4", ctx));
        let e32 = self.val(&format!("load i32, ptr {}", ep));
        let d64 = self.val(&format!("zext i32 {} to i64", d32));
        let e64 = self.val(&format!("zext i32 {} to i64", e32));
        let adat = self.val(&format!("inttoptr i64 {} to ptr", d64));
        let veg = self.val(&format!("inttoptr i64 {} to ptr", e64));
        let tul = self.val(&format!("icmp ugt i64 {}, 65535", off));
        let jo_off = self.lab("olvas.off");
        self.term(&format!("br i1 {}, label %{}, label %{}", tul, rossz, jo_off));
        self.block_start(&jo_off);
        let meret = self.p.records[rid].meret();
        let kezd = self.val(&format!("getelementptr i8, ptr {}, i64 {}", adat, off));
        let vegso = self.val(&format!("getelementptr i8, ptr {}, i64 {}", kezd, meret));
        let kilog = self.val(&format!("icmp ugt ptr {}, {}", vegso, veg));
        let olvas = self.lab("olvas");
        self.term(&format!("br i1 {}, label %{}, label %{}", kilog, rossz, olvas));

        // a mezők: nagy végű (hálózati) bájtsorrendből
        self.block_start(&olvas);
        let mut acc = "undef".to_string();
        let mut eltolas = 0u32;
        let mezok = self.p.records[rid].fields.clone();
        for (i, (_, t)) in mezok.iter().enumerate() {
            let Ty::Fixed(f) = t else { unreachable!() };
            let tt = f.ll();
            let p = self.val(&format!("getelementptr i8, ptr {}, i64 {}", kezd, eltolas));
            let mut x = self.val(&format!("load {}, ptr {}, align 1", tt, p));
            if f.bits > 8 {
                x = self.val(&format!("call {tt} @llvm.bswap.{tt}({tt} {x})"));
            }
            let x64 = if f.bits == 64 {
                x
            } else {
                let ext = if f.signed { "sext" } else { "zext" };
                self.val(&format!("{} {} {} to i64", ext, tt, x))
            };
            acc = self.val(&format!("insertvalue {} {}, i64 {}, {}", rec_ll, acc, x64, i));
            eltolas += f.bits / 8;
        }
        if let Some(slot) = &eredmeny {
            self.line(&format!("store {} {}, ptr {}", rec_ll, acc, slot));
        }
        self.term(&format!("br label %{}", vege));

        // hibaág: a kezelő
        self.block_start(&rossz);
        match handler {
            ElseHandler::Expr(h) => {
                let v = self.expr(h);
                if let (Some(slot), false) = (&eredmeny, h.ty == Ty::Void) {
                    let t = ll(self.p, ty);
                    self.line(&format!("store {} {}, ptr {}", t, v, slot));
                }
            }
            ElseHandler::Block(stmts, v) => {
                stmts.iter().for_each(|s| self.stmt(s));
                if let (Some(x), false) = (v, self.terminated) {
                    let val = self.expr(x);
                    if let Some(slot) = &eredmeny {
                        let t = ll(self.p, ty);
                        self.line(&format!("store {} {}, ptr {}", t, val, slot));
                    }
                }
            }
        }
        if !self.terminated {
            self.term(&format!("br label %{}", vege));
        }
        self.block_start(&vege);
        match eredmeny {
            Some(slot) => {
                let t = ll(self.p, ty);
                self.val(&format!("load {}, ptr {}", t, slot))
            }
            None => String::new(),
        }
    }
}

/// A bswap-deklarációk (a modul végére; a nem használtakat az LLVM elhagyja).
pub fn deklaraciok() -> &'static str {
    "declare i16 @llvm.bswap.i16(i16)\ndeclare i32 @llvm.bswap.i32(i32)\ndeclare i64 @llvm.bswap.i64(i64)\n"
}

// ---------------------------------------------------------------------------------------
// A lefordított ELF-objektum: a programok utasításai és a map-áthelyezések
// ---------------------------------------------------------------------------------------

/// Egy lefordított BPF-program: az utasítások (8 bájtosak) és az áthelyezések
/// (utasítás sorszáma, map sorszáma).
pub struct ProgKod {
    pub kod: Vec<u8>,
    pub athelyezes: Vec<(u32, u32)>,
    /// a BTF.ext rekordjai a programra: (utasítás, FUNC típus), (utasítás, fájlnév, sorszöveg, sor/oszlop)
    pub func_info: Vec<[u32; 2]>,
    pub line_info: Vec<[u32; 4]>,
}

/// A lefordított objektum: a programok és a közös BTF (a típusok és a sorok szövege).
pub struct Objektum {
    pub programok: Vec<ProgKod>,
    pub btf: Vec<u8>,
    /// a BTF-ből feloldandó kernelstruktúra-mezők ("struktúra.mező"); az áthelyezésben
    /// `MEZO_JEL | sorszám` jelöli őket
    pub mezok: Vec<String>,
}

/// Az áthelyezés célja nem map, hanem a `mezok` egy eleme.
pub const MEZO_JEL: u32 = 0x8000_0000;

/// A .BTF.ext egy blokkjának (func_info / line_info) rekordjai a megadott nevű szekcióhoz.
fn btf_ext_rekordok(btf: &[u8], ext: &[u8], resz_off: usize, resz_len: usize, szekcio: &str, mezok: usize) -> Vec<Vec<u32>> {
    let mut ki = Vec::new();
    let (Some(bhdr), Some(str_off), Some(ehdr)) = (u32_at(btf, 4), u32_at(btf, 16), u32_at(ext, 4)) else { return ki };
    let strtab = bhdr as usize + str_off as usize;
    let nev_at = |o: usize| -> String {
        let r = btf.get(strtab + o..).unwrap_or(&[]);
        let v = r.iter().position(|&c| c == 0).unwrap_or(r.len());
        String::from_utf8_lossy(&r[..v]).into_owned()
    };
    let kezd = ehdr as usize + resz_off;
    let veg = kezd + resz_len;
    let Some(rec) = u32_at(ext, kezd) else { return ki };
    let rec = rec as usize;
    let mut i = kezd + 4;
    while i + 8 <= veg {
        let (Some(sn), Some(db)) = (u32_at(ext, i), u32_at(ext, i + 4)) else { break };
        i += 8;
        let sajat = nev_at(sn as usize) == szekcio;
        for k in 0..db as usize {
            let a = i + k * rec;
            if sajat {
                let mut r: Vec<u32> = (0..mezok).filter_map(|m| u32_at(ext, a + m * 4)).collect();
                if r.len() == mezok {
                    r[0] /= 8; // bájteltolás → utasítás sorszáma
                    ki.push(r);
                }
            }
        }
        i += db as usize * rec;
    }
    ki
}

fn u16_at(b: &[u8], i: usize) -> Option<u16> {
    Some(u16::from_le_bytes(b.get(i..i + 2)?.try_into().ok()?))
}
fn u32_at(b: &[u8], i: usize) -> Option<u32> {
    Some(u32::from_le_bytes(b.get(i..i + 4)?.try_into().ok()?))
}
fn u64_at(b: &[u8], i: usize) -> Option<u64> {
    Some(u64::from_le_bytes(b.get(i..i + 8)?.try_into().ok()?))
}

struct Szekcio {
    nev: String,
    tipus: u32,
    offset: usize,
    meret: usize,
    link: u32,
    info: u32,
}

/// Az ELF64 (kis végű) objektumból a `aurela/<n>` szekciók kódja és áthelyezései.
pub fn objektum(elf: &[u8], programszam: usize) -> Result<Objektum, String> {
    let hibas = || "a BPF-objektum (ELF) nem értelmezhető".to_string();
    if elf.get(0..4) != Some(b"\x7fELF") || elf.get(4) != Some(&2) || elf.get(5) != Some(&1) {
        return Err(hibas());
    }
    let shoff = u64_at(elf, 0x28).ok_or_else(hibas)? as usize;
    let shentsize = u16_at(elf, 0x3A).ok_or_else(hibas)? as usize;
    let shnum = u16_at(elf, 0x3C).ok_or_else(hibas)? as usize;
    let shstrndx = u16_at(elf, 0x3E).ok_or_else(hibas)? as usize;
    let mut nyers = Vec::new();
    for i in 0..shnum {
        let h = shoff + i * shentsize;
        nyers.push((
            u32_at(elf, h).ok_or_else(hibas)?,
            u32_at(elf, h + 4).ok_or_else(hibas)?,
            u64_at(elf, h + 24).ok_or_else(hibas)? as usize,
            u64_at(elf, h + 32).ok_or_else(hibas)? as usize,
            u32_at(elf, h + 40).ok_or_else(hibas)?,
            u32_at(elf, h + 44).ok_or_else(hibas)?,
        ));
    }
    let (_, _, stroff, strmeret, _, _) = *nyers.get(shstrndx).ok_or_else(hibas)?;
    let nev_at = |tabla_off: usize, tabla_meret: usize, i: usize| -> String {
        let tabla = elf.get(tabla_off..tabla_off + tabla_meret).unwrap_or(&[]);
        let resz = tabla.get(i..).unwrap_or(&[]);
        let veg = resz.iter().position(|&c| c == 0).unwrap_or(resz.len());
        String::from_utf8_lossy(&resz[..veg]).into_owned()
    };
    let szekciok: Vec<Szekcio> = nyers
        .iter()
        .map(|&(nev, tipus, offset, meret, link, info)| Szekcio {
            nev: nev_at(stroff, strmeret, nev as usize),
            tipus,
            offset,
            meret,
            link,
            info,
        })
        .collect();

    // a nem beágyazott függvények a .text-be kerülnének: ilyennek nem szabad lennie
    if szekciok.iter().any(|s| s.nev == ".text" && s.meret > 0) {
        return Err("belső hiba: egy BPF-függvény nem ágyazódott be a programba".into());
    }
    for s in &szekciok {
        if (s.nev.starts_with(".rodata") || s.nev.starts_with(".data") || s.nev.starts_with(".bss")) && s.meret > 0 {
            return Err(format!("belső hiba: a BPF-kód adatszekciót használna ({})", s.nev));
        }
    }

    let mut ki = Vec::new();
    let mut mezok: Vec<String> = Vec::new();
    for n in 0..programszam {
        let nev = szekcio(n);
        let (idx, sz) = szekciok
            .iter()
            .enumerate()
            .find(|(_, s)| s.nev == nev)
            .ok_or_else(|| format!("belső hiba: hiányzik a(z) '{}' szekció a BPF-objektumból", nev))?;
        let kod = elf.get(sz.offset..sz.offset + sz.meret).ok_or_else(hibas)?.to_vec();
        let mut athelyezes = Vec::new();
        // SHT_REL = 9: az info a célszekció sorszáma, a link a szimbólumtábla
        for rel in szekciok.iter().filter(|s| s.tipus == 9 && s.info as usize == idx) {
            let symtab = szekciok.get(rel.link as usize).ok_or_else(hibas)?;
            let strtab = szekciok.get(symtab.link as usize).ok_or_else(hibas)?;
            for k in 0..rel.meret / 16 {
                let r = rel.offset + k * 16;
                let hely = u64_at(elf, r).ok_or_else(hibas)?;
                let info = u64_at(elf, r + 8).ok_or_else(hibas)?;
                let (sym, tipus) = ((info >> 32) as usize, info as u32);
                let s = symtab.offset + sym * 24;
                let snev = nev_at(strtab.offset, strtab.meret, u32_at(elf, s).ok_or_else(hibas)? as usize);
                // R_BPF_64_64 = 1: ld_imm64 egy szimbólumra: map vagy kernelstruktúra-mező
                let map = snev.strip_prefix("aur.map.").and_then(|m| m.parse::<u32>().ok());
                // R_BPF_64_32 = 10: hívás egy külső függvényre – kfunc (a betöltő a kernel BTF-jéből oldja fel)
                if let (10, Some(kf)) = (tipus, snev.strip_prefix("aur.kfunc.")) {
                    let nev = format!("kfunc:{}", kf);
                    let k = match mezok.iter().position(|m| *m == nev) {
                        Some(k) => k,
                        None => {
                            mezok.push(nev);
                            mezok.len() - 1
                        }
                    };
                    athelyezes.push(((hely / 8) as u32, MEZO_JEL | k as u32));
                    continue;
                }
                if let (1, Some(mezo)) = (tipus, snev.strip_prefix("aur.btf.")) {
                    let k = match mezok.iter().position(|m| m == mezo) {
                        Some(k) => k,
                        None => {
                            mezok.push(mezo.to_string());
                            mezok.len() - 1
                        }
                    };
                    athelyezes.push(((hely / 8) as u32, MEZO_JEL | k as u32));
                    continue;
                }
                match (tipus, map) {
                    (1, Some(m)) => athelyezes.push(((hely / 8) as u32, m)),
                    _ => {
                        return Err(format!(
                            "belső hiba: nem támogatott áthelyezés a BPF-kódban ('{}', típus {})",
                            snev, tipus
                        ))
                    }
                }
            }
        }
        // hibakeresési információ (ha a clang készített BTF-et)
        let szek = |nev: &str| szekciok.iter().find(|s| s.nev == nev).and_then(|s| elf.get(s.offset..s.offset + s.meret));
        let (mut func_info, mut line_info) = (Vec::new(), Vec::new());
        if let (Some(btf), Some(ext)) = (szek(".BTF"), szek(".BTF.ext")) {
            if let (Some(fo), Some(fl), Some(lo), Some(ll_)) = (u32_at(ext, 8), u32_at(ext, 12), u32_at(ext, 16), u32_at(ext, 20)) {
                func_info = btf_ext_rekordok(btf, ext, fo as usize, fl as usize, &nev, 2).into_iter().map(|r| [r[0], r[1]]).collect();
                line_info = btf_ext_rekordok(btf, ext, lo as usize, ll_ as usize, &nev, 4).into_iter().map(|r| [r[0], r[1], r[2], r[3]]).collect();
            }
        }
        ki.push(ProgKod { kod, athelyezes, func_info, line_info });
    }
    let btf = szekciok.iter().find(|s| s.nev == ".BTF").and_then(|s| elf.get(s.offset..s.offset + s.meret)).map(<[u8]>::to_vec).unwrap_or_default();
    Ok(Objektum { programok: ki, btf, mezok })
}

// ---------------------------------------------------------------------------------------
// A natív programba ágyazott leírás
// ---------------------------------------------------------------------------------------

fn cstr(nev: &str, s: &str, out: &mut String) -> String {
    let mut enc = String::new();
    for b in s.bytes() {
        if b.is_ascii_alphanumeric() || b" ._/-:".contains(&b) {
            enc.push(b as char);
        } else {
            let _ = write!(enc, "\\{:02X}", b);
        }
    }
    let _ = writeln!(out, "@\"{}\" = private constant [{} x i8] c\"{}\\00\"", nev, s.len() + 1, enc);
    format!("@\"{}\"", nev)
}

/// A futtatókörnyezet `bpf` rétegének táblái (`aur_bpf_programok`, `aur_bpf_mapok`).
pub fn tabla_ir(p: &TProgram, obj: &Objektum) -> String {
    let kodok = &obj.programok;
    let mut out = String::from("\n; BPF-programok és -mapek (a runtime/bpf.c tölti be)\n");
    let mut btf = String::new();
    for b in &obj.btf {
        let _ = write!(btf, "\\{:02X}", b);
    }
    let _ = writeln!(out, "@aur_bpf_btf = constant [{} x i8] c\"{}\"", obj.btf.len(), btf);
    let _ = writeln!(out, "@aur_bpf_btf_meret = constant i64 {}", obj.btf.len());
    let mut mezo_nevek = Vec::new();
    for (k, m) in obj.mezok.iter().enumerate() {
        mezo_nevek.push(format!("ptr {}", cstr(&format!("aur.bpf.mezo.{k}"), m, &mut out)));
    }
    let _ = writeln!(out, "@aur_bpf_mezok = constant [{} x ptr] [{}]", mezo_nevek.len(), mezo_nevek.join(", "));
    let tomb = |nev: String, xs: Vec<u32>, out: &mut String| -> String {
        if xs.is_empty() {
            return "null".into();
        }
        let e: Vec<String> = xs.iter().map(|x| format!("i32 {}", x)).collect();
        let _ = writeln!(out, "@\"{}\" = private constant [{} x i32] [{}]", nev, e.len(), e.join(", "));
        format!("@\"{}\"", nev)
    };
    let mut sorok = Vec::new();
    for (i, (prog, k)) in p.bpf_programok.iter().zip(kodok).enumerate() {
        let mut bajtok = String::new();
        for b in &k.kod {
            let _ = write!(bajtok, "\\{:02X}", b);
        }
        let _ = writeln!(out, "@\"aur.bpf.kod.{i}\" = private constant [{} x i8] c\"{}\"", k.kod.len(), bajtok);
        let rel = if k.athelyezes.is_empty() {
            "null".to_string()
        } else {
            let elemek: Vec<String> = k.athelyezes.iter().flat_map(|(u, m)| [format!("i64 {}", u), format!("i64 {}", m)]).collect();
            let _ = writeln!(out, "@\"aur.bpf.rel.{i}\" = private constant [{} x i64] [{}]", elemek.len(), elemek.join(", "));
            format!("@\"aur.bpf.rel.{i}\"")
        };
        let tipus = cstr(&format!("aur.bpf.tipus.{i}"), &prog.tipus, &mut out);
        let nev = cstr(&format!("aur.bpf.nev.{i}"), &prog.func, &mut out);
        let fi = tomb(format!("aur.bpf.fi.{i}"), k.func_info.iter().flatten().copied().collect(), &mut out);
        let li = tomb(format!("aur.bpf.li.{i}"), k.line_info.iter().flatten().copied().collect(), &mut out);
        sorok.push(format!(
            "{{ ptr, i64, ptr, i64, ptr, ptr, ptr, i64, ptr, i64 }} {{ ptr @\"aur.bpf.kod.{i}\", i64 {}, ptr {}, i64 {}, ptr {}, ptr {}, ptr {}, i64 {}, ptr {}, i64 {} }}",
            k.kod.len() / 8,
            rel,
            k.athelyezes.len(),
            tipus,
            nev,
            fi,
            k.func_info.len(),
            li,
            k.line_info.len()
        ));
    }
    let _ = writeln!(
        out,
        "@aur_bpf_programok = constant [{} x {{ ptr, i64, ptr, i64, ptr, ptr, ptr, i64, ptr, i64 }}] [{}]",
        sorok.len(),
        sorok.join(", ")
    );
    let _ = writeln!(out, "@aur_bpf_programszam = constant i64 {}", sorok.len());
    let mut mapok = Vec::new();
    for (i, m) in p.bpf_mapok.iter().enumerate() {
        let nev = cstr(&format!("aur.bpf.map.{i}"), &m.nev, &mut out);
        // jelzők: 1 = előjeles kulcs, 2 = előjeles érték, 4 = bool kulcs, 8 = u64 kulcs (a kulcslistához),
        // 16 = gyűrűpuffer (RINGBUF; a max a méret bájtban)
        let u64_kulcs = matches!(m.kulcs, Ty::Fixed(f) if f.bits == 64 && !f.signed);
        let jelzok = elojeles(&m.kulcs) as i64
            | (elojeles(&m.ertek) as i64) << 1
            | ((m.kulcs == Ty::Bool) as i64) << 2
            | (u64_kulcs as i64) << 3
            | (m.gyuru.is_some() as i64) << 4;
        mapok.push(format!(
            "{{ i64, i64, i64, i64, ptr }} {{ i64 {}, i64 {}, i64 {}, i64 {}, ptr {} }}",
            map_meret(&m.kulcs),
            map_meret(&m.ertek),
            m.max,
            jelzok,
            nev
        ));
    }
    let _ = writeln!(
        out,
        "@aur_bpf_mapok = constant [{} x {{ i64, i64, i64, i64, ptr }}] [{}]",
        mapok.len(),
        mapok.join(", ")
    );
    let _ = writeln!(out, "@aur_bpf_mapszam = constant i64 {}", mapok.len());
    out
}
