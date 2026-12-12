//! GPU-támogatás: a `gpu.map` / `gpu.reduce` függvényeiből OpenCL-kernel készül.
//!
//! - `validate`: a képesség-ellenőrzővel (`kepesseg.rs`) ellenőrzi, hogy a függvény (és amit
//!   meghív) futtatható-e GPU-n: számok (fix szélességűek is), `bool` és olvasható rekordok, helyi
//!   változók, if / while / for, `math` / `bit` függvények és más ilyen függvények hívása
//!   (rekurzió nélkül); nincs heapfoglalás (rekord létrehozása sem), modulváltozó, kiírás
//! - `emit`: SPIR-V-re szánt LLVM IR (`spirv64`) a kernelekkel és a segédfüggvényekkel; ebből a
//!   clang SPIR-V binárist készít, amely a futtatható programba ágyazódik
//!
//! A listák elemei a memóriában 8 bájtosak (a bool i64), így a kernel i64-ként olvas és ír.
//! Rekordelemű listánál a gazdagép a mezőket egymás után, mezőnként 8 bájton adja át (az f32
//! mező az alsó 4 bájton float-ként); a GPU-n a rekordérték a mezőire mutató pointer.
//!
//! Futásidejű hiba (osztás nullával, túlcsordulás, átváltás) a GPU-n is ugyanaz, mint a CPU-n:
//! minden függvény rejtett első paramétere a munkaelem hibarekesze (`[6 x i64]`: jelző, fajta,
//! sor, három adat). Hiba esetén a függvény kitölti és nullával tér vissza, a hívó a hívás után
//! ellenőrzi; a kernel az első hibát a közös hibapufferbe másolja, és a futtatókörnyezet a
//! kernel után ugyanazzal az üzenettel áll le, mint a CPU-s változat.

use std::collections::{BTreeSet, HashMap, HashSet};
use std::fmt::Write as _;

use crate::error::CompileError;
use crate::kepesseg::{self, Cel, FnKep};
use crate::tast::*;

fn find<'a>(p: &'a TProgram, symbol: &str) -> &'a TFunction {
    p.functions.iter().find(|f| f.symbol == symbol).expect("ismeretlen függvény")
}

/// A GPU-n futtatandó függvény szimbóluma (lambda vagy nevesített függvény).
pub fn kernel_symbol(func: &TExpr) -> &str {
    match &func.kind {
        TExprKind::Closure { func, .. } | TExprKind::FnRef(func) => func,
        _ => unreachable!("a típusellenőrző csak lambdát és függvénynevet enged"),
    }
}

// ---------------------------------------------------------------------------------------
// Ellenőrzés
// ---------------------------------------------------------------------------------------

pub fn validate(p: &TProgram, tabla: &HashMap<String, FnKep>) -> Result<(), (usize, CompileError)> {
    let mut sites = Vec::new();
    for f in &p.functions {
        for s in &f.body {
            visit_stmt(s, &mut |e| {
                if let TExprKind::Gpu { func, site, .. } = &e.kind {
                    sites.push((kernel_symbol(func).to_string(), *site));
                }
            });
        }
    }
    // a képesség-ellenőrző a GPU tiltólistájával: heapfoglalás (rekord létrehozása is),
    // modulváltozó, async, kiírás, C-hívás, függvényérték és rekurzió nem lehet; a lambda
    // rekordot nem kaphat el (a kernel csak számot kap paraméterként)
    for (symbol, (module, pos)) in sites {
        let f = find(p, &symbol);
        if let Some(env) = &f.env {
            if let Some(&id) = env.iter().find(|&&id| matches!(f.locals[id].ty, Ty::Record(..))) {
                return Err((
                    module,
                    CompileError::new(
                        pos,
                        format!("ez a függvény nem futtatható GPU-n: a lambda rekordot kap el ('{}')", f.locals[id].name),
                    ),
                ));
            }
        }
        kepesseg::ellenoriz(tabla, &symbol, Cel::Gpu).map_err(|s| {
            let hol = if s.pos.line != pos.line || s.modul != module { format!(" ({}. sor)", s.pos.line) } else { String::new() };
            (module, CompileError::new(pos, format!("ez a függvény nem futtatható GPU-n: {}{}{}", s.ok, hol, s.lanc_szoveg())))
        })?;
    }
    Ok(())
}

/// Bejárja az utasításban előforduló összes kifejezést.
pub fn visit_stmt(s: &TStmt, f: &mut dyn FnMut(&TExpr)) {
    match s {
        TStmt::Sor(_) => {}
        TStmt::Store(place, v) => {
            for a in &place.path {
                if let Access::Index(i, _) | Access::MapKey(i, _) = a {
                    visit_expr(i, f);
                }
            }
            visit_expr(v, f);
        }
        TStmt::If { branches, else_body } => {
            for (c, b) in branches {
                visit_expr(c, f);
                b.iter().for_each(|s| visit_stmt(s, f));
            }
            else_body.iter().for_each(|s| visit_stmt(s, f));
        }
        TStmt::While { cond, body } => {
            visit_expr(cond, f);
            body.iter().for_each(|s| visit_stmt(s, f));
        }
        TStmt::Return(Some(e)) | TStmt::Expr(e) => visit_expr(e, f),
        TStmt::Return(None) | TStmt::Break | TStmt::Continue => {}
        TStmt::Atiranyit { celok, body, .. } => {
            celok.iter().for_each(|(_, _, c)| visit_expr(c, f));
            visit_stmt(body, f);
        }
    }
}

fn visit_expr(e: &TExpr, f: &mut dyn FnMut(&TExpr)) {
    f(e);
    let mut v = |x: &TExpr| visit_expr(x, f);
    match &e.kind {
        TExprKind::Int(_)
        | TExprKind::Float(_)
        | TExprKind::Bool(_)
        | TExprKind::Str(_)
        | TExprKind::Static(_)
        | TExprKind::Local(_)
        | TExprKind::Global(_)
        | TExprKind::FnRef(_)
        | TExprKind::MakeOk(None) => {}
        TExprKind::Unary(_, x)
        | TExprKind::Cast(x)
        | TExprKind::Atvalt(x, _)
        | TExprKind::Print(x)
        | TExprKind::Field(x, _)
        | TExprKind::Len(x)
        | TExprKind::Await(x)
        | TExprKind::MakeErr(x)
        | TExprKind::MakeOk(Some(x))
        | TExprKind::Try { inner: x, .. } => v(x),
        TExprKind::Binary(_, a, b, _) | TExprKind::Index(a, b, _) | TExprKind::MapGet(a, b, _) => {
            v(a);
            v(b);
        }
        TExprKind::Call { args, .. }
        | TExprKind::Spawn { args, .. }
        | TExprKind::Builtin(_, args)
        | TExprKind::RtCall { args, .. }
        | TExprKind::KulsoHivas { args, .. }
        | TExprKind::Tuple(args)
        | TExprKind::Record(_, args)
        | TExprKind::List(args)
        | TExprKind::Closure { captures: args, .. }
        | TExprKind::Bit(_, args)
        | TExprKind::Bpf(_, args) => args.iter().for_each(&mut v),
        TExprKind::Map(entries) => {
            for (a, b) in entries {
                v(a);
                v(b);
            }
        }
        TExprKind::CallValue { callee, args } => {
            v(callee);
            args.iter().for_each(&mut v);
        }
        TExprKind::ListOp { list, func, init, .. } => {
            v(list);
            v(func);
            if let Some(i) = init {
                v(i);
            }
        }
        TExprKind::Push(place, x) => {
            for a in &place.path {
                if let Access::Index(i, _) | Access::MapKey(i, _) = a {
                    v(i);
                }
            }
            v(x);
        }
        TExprKind::Pop(place, _) => {
            for a in &place.path {
                if let Access::Index(i, _) | Access::MapKey(i, _) = a {
                    v(i);
                }
            }
        }
        TExprKind::ListMut { args, .. } => args.iter().for_each(&mut v),
        TExprKind::Else { value, handler, .. } => {
            v(value);
            match handler {
                ElseHandler::Expr(h) => v(h),
                ElseHandler::Block(b, val) => {
                    b.iter().for_each(|s| visit_stmt(s, f));
                    if let Some(x) = val {
                        visit_expr(x, f);
                    }
                }
            }
        }
        TExprKind::Gpu { list, func, init, .. } => {
            v(list);
            v(func);
            if let Some(i) = init {
                v(i);
            }
        }
    }
}

// ---------------------------------------------------------------------------------------
// GPU-kód generálása (SPIR-V-re szánt LLVM IR)
// ---------------------------------------------------------------------------------------

/// Egy `gpu.map` / `gpu.reduce` hívás adatai.
pub struct Site {
    pub op: GpuOp,
    pub func: String,
    pub elem: Ty,
    /// zip: a második lista elemtípusa (egyébként azonos az elemtípussal)
    pub elem2: Ty,
    /// map: az eredményelem típusa; reduce: azonos az elemtípussal
    pub out: Ty,
}

pub struct Output {
    pub ir: String,
    /// helyenként: használ-e 64 bites lebegőpontos számot (ehhez az eszköz fp64-támogatása kell)
    pub uses_f64: Vec<bool>,
}

pub fn kernel_name(index: usize) -> String {
    format!("aur_k{}", index)
}

/// Hibafajták a hibarekeszben (a futtatókörnyezet `gpu_hiba` függvénye ugyanígy értelmezi).
const H_OSZTAS_NULLA: i64 = 1;
const H_OSZTAS_TUL: i64 = 2;
const H_TULCSORDULAS: i64 = 3;
const H_ATVALT: i64 = 4;
const H_ATVALT_FLOAT: i64 = 5;
const H_ATVALT_F32: i64 = 6;

/// Egy rekordtípus mezőinek típusai (a GPU-n a rekord a mezőire mutató pointer).
fn mezok(p: &TProgram, t: &Ty) -> Vec<Ty> {
    match t {
        Ty::Record(id, _) => p.records[*id].fields.iter().map(|(_, t)| t.clone()).collect(),
        _ => Vec::new(),
    }
}

pub fn emit(p: &TProgram, sites: &[Site]) -> Output {
    let mut out = String::new();
    out.push_str("; Aurela GPU-kernelek (SPIR-V / OpenCL)\n");
    out.push_str("target triple = \"spirv64-unknown-unknown\"\n\n");
    out.push_str("declare spir_func i64 @_Z13get_global_idj(i32)\n");

    let mut builtins = BTreeSet::new();
    let mut emitted = HashSet::new();
    let mut functions = String::new();
    let mut kernels = String::new();
    let mut uses_f64 = Vec::new();

    for (i, site) in sites.iter().enumerate() {
        // a kernel által elérhető függvények (a meghívottakkal együtt)
        let mut work = vec![site.func.clone()];
        let mut reach = Vec::new();
        let mut seen = HashSet::new();
        while let Some(sym) = work.pop() {
            if !seen.insert(sym.clone()) {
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
            reach.push(sym);
        }
        let float = |t: &Ty| *t == Ty::Float || mezok(p, t).contains(&Ty::Float);
        let f64 = float(&site.elem)
            || float(&site.elem2)
            || site.out == Ty::Float
            || reach.iter().any(|s| {
                let f = find(p, s);
                f.ret == Ty::Float || f.locals.iter().any(|l| float(&l.ty))
            });
        uses_f64.push(f64);
        for sym in &reach {
            if emitted.insert(sym.clone()) {
                functions.push_str(&FnEmit::new(p, find(p, sym), &mut builtins).emit());
                functions.push('\n');
            }
        }
        kernels.push_str(&kernel(p, i, site));
        kernels.push('\n');
    }
    for b in &builtins {
        out.push_str(b);
        out.push('\n');
    }
    out.push('\n');
    out.push_str(&functions);
    out.push_str(&kernels);
    Output { ir: out, uses_f64 }
}

fn ll(t: &Ty) -> &'static str {
    match t {
        Ty::Int | Ty::Fixed(_) => "i64",
        Ty::Float => "double",
        Ty::F32 => "float",
        Ty::Bool => "i1",
        Ty::Void => "void",
        Ty::Record(..) => "ptr addrspace(1)",
        other => unreachable!("nem GPU-típus: {:?}", other),
    }
}

fn gpu_symbol(symbol: &str) -> String {
    format!("@\"g.{}\"", symbol)
}

/// Az elkapott változók (lambdánál) a GPU-függvény első paraméterei.
fn captures(f: &TFunction) -> Vec<Ty> {
    f.env.as_ref().map(|e| e.iter().map(|&id| f.locals[id].ty.clone()).collect()).unwrap_or_default()
}

/// i64 minta → érték (`name` = új regiszter)
fn from_bits(name: &str, raw: &str, t: &Ty) -> String {
    match t {
        Ty::Int | Ty::Fixed(_) => format!("  {name} = add i64 {raw}, 0\n"),
        Ty::Float => format!("  {name} = bitcast i64 {raw} to double\n"),
        // rekordmezőként: az alsó 4 bájton float
        Ty::F32 => format!("  {name}.lo = trunc i64 {raw} to i32\n  {name} = bitcast i32 {name}.lo to float\n"),
        _ => format!("  {name} = trunc i64 {raw} to i1\n"),
    }
}

fn to_bits(name: &str, v: &str, t: &Ty) -> String {
    match t {
        Ty::Int | Ty::Fixed(_) => format!("  {name} = add i64 {v}, 0\n"),
        Ty::Float => format!("  {name} = bitcast double {v} to i64\n"),
        _ => format!("  {name} = zext i1 {v} to i64\n"),
    }
}

/// Egy elem betöltése a GPU-pufferből: az f32 4 bájtos float-ként áll benne (a gazdagép
/// alakítja át), a többi 8 bájtos mintaként.
fn elem_be(name: &str, buf: &str, idx: &str, t: &Ty, mezoszam: usize) -> String {
    if mezoszam > 0 {
        // rekord: a mezői a pufferben egymás után; az érték az első mezőre mutat
        return format!(
            "  {name}.i = mul i64 {idx}, {mezoszam}\n  {name} = getelementptr inbounds i64, ptr addrspace(1) {buf}, i64 {name}.i\n"
        );
    }
    if *t == Ty::F32 {
        return format!(
            "  {name}.p = getelementptr inbounds float, ptr addrspace(1) {buf}, i64 {idx}\n  {name} = load float, ptr addrspace(1) {name}.p\n"
        );
    }
    let mut s = format!(
        "  {name}.p = getelementptr inbounds i64, ptr addrspace(1) {buf}, i64 {idx}\n  {name}.raw = load i64, ptr addrspace(1) {name}.p\n"
    );
    s.push_str(&from_bits(name, &format!("{name}.raw"), t));
    s
}

fn elem_ki(v: &str, buf: &str, idx: &str, t: &Ty, nev: &str) -> String {
    if *t == Ty::F32 {
        return format!(
            "  {nev}.q = getelementptr inbounds float, ptr addrspace(1) {buf}, i64 {idx}\n  store float {v}, ptr addrspace(1) {nev}.q\n"
        );
    }
    let mut s = to_bits(&format!("{nev}.b"), v, t);
    let _ = write!(
        s,
        "  {nev}.q = getelementptr inbounds i64, ptr addrspace(1) {buf}, i64 {idx}\n  store i64 {nev}.b, ptr addrspace(1) {nev}.q\n"
    );
    s
}

/// A kernel: map esetén elemenként hívja a függvényt; reduce esetén minden munkaelem egy
/// `chunk` hosszú szeletet összesít (a részeredményeket a futtatókörnyezet fűzi össze).
fn kernel(p: &TProgram, index: usize, site: &Site) -> String {
    let f = find(p, &site.func);
    let caps = captures(f);
    let mut params = vec![
        "ptr addrspace(1) %be".to_string(),
        "ptr addrspace(1) %ki".to_string(),
        "i64 %n".to_string(),
        "ptr addrspace(1) %hiba".to_string(),
    ];
    if site.op == GpuOp::Reduce {
        params.push("i64 %chunk".into());
    }
    // az elkapott értékek kernelparaméterként jönnek (a bool i64-ként)
    let mut pre = String::new();
    let mut cap_args = Vec::new();
    for (k, t) in caps.iter().enumerate() {
        match t {
            Ty::Float => {
                params.push(format!("double %c{k}"));
                cap_args.push(format!("double %c{k}"));
            }
            Ty::F32 => {
                params.push(format!("float %c{k}"));
                cap_args.push(format!("float %c{k}"));
            }
            Ty::Int | Ty::Fixed(_) => {
                params.push(format!("i64 %c{k}"));
                cap_args.push(format!("i64 %c{k}"));
            }
            _ => {
                params.push(format!("i64 %cw{k}"));
                let _ = writeln!(pre, "  %c{k} = trunc i64 %cw{k} to i1");
                cap_args.push(format!("i1 %c{k}"));
            }
        }
    }
    let callee = gpu_symbol(&site.func);
    let t = &site.elem;
    let mut b = String::new();
    if site.op == GpuOp::Zip {
        // a második bemenet a kernel 5. paramétere (az elkapott értékek előtt)
        params.insert(4, "ptr addrspace(1) %be2".to_string());
    }
    let _ = writeln!(b, "define spir_kernel void @{}({}) {{\nentry:", kernel_name(index), params.join(", "));
    b.push_str(&pre);
    // a munkaelem hibarekesze (a hívott függvények rejtett első paramétere)
    b.push_str("  %h = alloca [6 x i64]\n  store i64 0, ptr %h\n");
    let mut cap_args = cap_args;
    cap_args.insert(0, "ptr %h".to_string());
    let n1 = mezok(p, &site.elem).len();
    let n2 = mezok(p, &site.elem2).len();
    match site.op {
        GpuOp::Map | GpuOp::Zip => {
            let u = &site.out;
            b.push_str("  %i = call spir_func i64 @_Z13get_global_idj(i32 0)\n");
            b.push_str("  %ok = icmp slt i64 %i, %n\n  br i1 %ok, label %body, label %end\nbody:\n");
            b.push_str(&elem_be("%x", "%be", "%i", t, n1));
            let mut args = cap_args.clone();
            args.push(format!("{} %x", ll(t)));
            if site.op == GpuOp::Zip {
                b.push_str(&elem_be("%y", "%be2", "%i", &site.elem2, n2));
                args.push(format!("{} %y", ll(&site.elem2)));
            }
            let _ = writeln!(b, "  %r = call spir_func {} {}({})", ll(u), callee, args.join(", "));
            b.push_str("  %hv = load i64, ptr %h\n  %hb = icmp ne i64 %hv, 0\n  br i1 %hb, label %herr, label %store\nstore:\n");
            b.push_str(&elem_ki("%r", "%ki", "%i", u, "%o"));
            b.push_str("  br label %end\n");
            b.push_str(HIBA_MASOL);
            b.push_str("end:\n  ret void\n}\n");
        }
        GpuOp::Reduce => {
            let tl = ll(t);
            let _ = writeln!(b, "  %acc = alloca {tl}\n  %j = alloca i64");
            b.push_str("  %id = call spir_func i64 @_Z13get_global_idj(i32 0)\n");
            b.push_str("  %start = mul i64 %id, %chunk\n");
            b.push_str("  %ok = icmp slt i64 %start, %n\n  br i1 %ok, label %body, label %end\nbody:\n");
            b.push_str("  %e0 = add i64 %start, %chunk\n  %lt = icmp slt i64 %e0, %n\n");
            b.push_str("  %stop = select i1 %lt, i64 %e0, i64 %n\n");
            b.push_str(&elem_be("%x0", "%be", "%start", t, 0));
            let _ = writeln!(b, "  store {tl} %x0, ptr %acc");
            b.push_str("  %s1 = add i64 %start, 1\n  store i64 %s1, ptr %j\n  br label %cond\ncond:\n");
            b.push_str("  %jv = load i64, ptr %j\n  %more = icmp slt i64 %jv, %stop\n");
            b.push_str("  br i1 %more, label %loop, label %done\nloop:\n");
            let _ = writeln!(b, "  %a = load {tl}, ptr %acc");
            b.push_str(&elem_be("%xj", "%be", "%jv", t, 0));
            let mut args = cap_args.clone();
            args.push(format!("{tl} %a"));
            args.push(format!("{tl} %xj"));
            let _ = writeln!(b, "  %r = call spir_func {tl} {}({})", callee, args.join(", "));
            b.push_str("  %hv = load i64, ptr %h\n  %hb = icmp ne i64 %hv, 0\n  br i1 %hb, label %herr, label %next\nnext:\n");
            let _ = writeln!(b, "  store {tl} %r, ptr %acc");
            b.push_str("  %jn = add i64 %jv, 1\n  store i64 %jn, ptr %j\n  br label %cond\ndone:\n");
            let _ = writeln!(b, "  %res = load {tl}, ptr %acc");
            b.push_str(&elem_ki("%res", "%ki", "%id", t, "%o"));
            b.push_str("  br label %end\n");
            b.push_str(HIBA_MASOL);
            b.push_str("end:\n  ret void\n}\n");
        }
    }
    b
}

/// A kernel hibaága: az első hibázó munkaelem (atomi zárral a hibapuffer első 4 bájtján) a
/// hibarekeszét a közös pufferbe másolja.
const HIBA_MASOL: &str = "herr:
  %hz = cmpxchg ptr addrspace(1) %hiba, i32 0, i32 1 syncscope(\"device\") monotonic monotonic
  %hnyert = extractvalue { i32, i1 } %hz, 1
  br i1 %hnyert, label %hmasol, label %end
hmasol:
  %hp1 = getelementptr inbounds i64, ptr %h, i64 1
  %hq1 = getelementptr inbounds i64, ptr addrspace(1) %hiba, i64 1
  %hv1 = load i64, ptr %hp1
  store i64 %hv1, ptr addrspace(1) %hq1
  %hp2 = getelementptr inbounds i64, ptr %h, i64 2
  %hq2 = getelementptr inbounds i64, ptr addrspace(1) %hiba, i64 2
  %hv2 = load i64, ptr %hp2
  store i64 %hv2, ptr addrspace(1) %hq2
  %hp3 = getelementptr inbounds i64, ptr %h, i64 3
  %hq3 = getelementptr inbounds i64, ptr addrspace(1) %hiba, i64 3
  %hv3 = load i64, ptr %hp3
  store i64 %hv3, ptr addrspace(1) %hq3
  %hp4 = getelementptr inbounds i64, ptr %h, i64 4
  %hq4 = getelementptr inbounds i64, ptr addrspace(1) %hiba, i64 4
  %hv4 = load i64, ptr %hp4
  store i64 %hv4, ptr addrspace(1) %hq4
  %hp5 = getelementptr inbounds i64, ptr %h, i64 5
  %hq5 = getelementptr inbounds i64, ptr addrspace(1) %hiba, i64 5
  %hv5 = load i64, ptr %hp5
  store i64 %hv5, ptr addrspace(1) %hq5
  br label %end
";

/// Egy Aurela-függvény GPU-változata (`spir_func`), a számokra korlátozott részhalmazban.
struct FnEmit<'a> {
    p: &'a TProgram,
    f: &'a TFunction,
    builtins: &'a mut BTreeSet<String>,
    body: String,
    slots: Vec<String>,
    tmp: usize,
    label: usize,
    current: String,
    terminated: bool,
    loops: Vec<(String, String)>,
    /// van-e hibaág (akkor a függvény végén a `hiba.ki` blokk nullával tér vissza)
    hiba_ag: bool,
    /// az éppen fordított utasítás forrássora
    sor: usize,
}

impl<'a> FnEmit<'a> {
    fn new(p: &'a TProgram, f: &'a TFunction, builtins: &'a mut BTreeSet<String>) -> Self {
        FnEmit {
            p,
            f,
            builtins,
            body: String::new(),
            slots: Vec::new(),
            tmp: 0,
            label: 0,
            current: "entry".into(),
            terminated: false,
            loops: Vec::new(),
            hiba_ag: false,
            sor: 0,
        }
    }

    fn emit(mut self) -> String {
        let f = self.f;
        let mut allocas = String::new();
        self.slots = (0..f.locals.len()).map(|i| format!("%v{}", i)).collect();
        for (i, l) in f.locals.iter().enumerate() {
            let _ = writeln!(allocas, "  %v{} = alloca {}", i, ll(&l.ty));
        }
        // paraméterek: az elkapott változók, majd a függvény paraméterei
        let mut ids: Vec<LocalId> = f.env.clone().unwrap_or_default();
        ids.extend(&f.params);
        let mut params = vec!["ptr %h".to_string()];
        for id in ids {
            let t = ll(&f.locals[id].ty);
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
        if self.hiba_ag {
            let _ = write!(self.body, "hiba.ki:\n  {}\n", self.visszaad_nulla());
        }
        format!(
            "define internal spir_func {} {}({}) {{\nentry:\n{}{}}}\n",
            ll(&f.ret),
            gpu_symbol(&f.symbol),
            params.join(", "),
            allocas,
            self.body
        )
    }

    /// Visszatérés a függvény típusának nullaértékével (a hibaág használja: az eredményt a hívó
    /// úgysem használja fel).
    fn visszaad_nulla(&self) -> String {
        match &self.f.ret {
            Ty::Void => "ret void".into(),
            Ty::Float => "ret double 0.0".into(),
            Ty::F32 => "ret float 0.0".into(),
            Ty::Bool => "ret i1 false".into(),
            Ty::Record(..) => "ret ptr addrspace(1) null".into(),
            _ => "ret i64 0".into(),
        }
    }

    /// Ha `feltetel` igaz: a hiba a munkaelem hibarekeszébe kerül, és a függvény visszatér.
    fn hiba(&mut self, feltetel: &str, fajta: i64, sor: usize, adat: [&str; 3]) {
        let hl = self.lab("hiba");
        let ok = self.lab("ok");
        self.term(&format!("br i1 {}, label %{}, label %{}", feltetel, hl, ok));
        self.block_start(&hl);
        let ertekek = [fajta.to_string(), sor.to_string(), adat[0].to_string(), adat[1].to_string(), adat[2].to_string()];
        for (k, v) in ertekek.iter().enumerate() {
            let q = self.val(&format!("getelementptr inbounds i64, ptr %h, i64 {}", k + 1));
            self.line(&format!("store i64 {}, ptr {}", v, q));
        }
        self.line("store i64 1, ptr %h");
        self.term("br label %hiba.ki");
        self.hiba_ag = true;
        self.block_start(&ok);
    }

    /// Hívás után: ha a hívott függvény hibát jelzett, ez is visszatér.
    fn hiba_utan_hivas(&mut self) {
        let v = self.val("load i64, ptr %h");
        let b = self.val(&format!("icmp ne i64 {}, 0", v));
        let ok = self.lab("hivas.ok");
        self.term(&format!("br i1 {}, label %hiba.ki, label %{}", b, ok));
        self.hiba_ag = true;
        self.block_start(&ok);
    }

    /// Fix szélességű egészek művelete (a tárolt alak normalizált i64): mint a CPU-n, a
    /// túlcsordulás és a nullával osztás hiba, a +% -% *% körbefordul.
    fn fix_binary(&mut self, op: BinOp, f: FixInt, a: &str, b: &str, sor: usize) -> String {
        let kod = f.kod().to_string();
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
        if let Some(pred) = pred {
            return self.val(&format!("icmp {} i64 {}, {}", pred, a, b));
        }
        let u64_ = !f.signed && f.bits == 64;
        let (min, max) = (f.min() as i64, f.max() as i64);
        match op {
            BinOp::Add | BinOp::Sub | BinOp::Mul => {
                let instr = match op {
                    BinOp::Add => "add",
                    BinOp::Sub => "sub",
                    _ => "mul",
                };
                let r = self.val(&format!("{} i64 {}, {}", instr, a, b));
                let rossz = if u64_ {
                    match op {
                        BinOp::Add => self.val(&format!("icmp ult i64 {}, {}", r, a)),
                        BinOp::Sub => self.val(&format!("icmp ult i64 {}, {}", a, b)),
                        _ => {
                            let nz = self.val(&format!("icmp ne i64 {}, 0", a));
                            let oszto = self.val(&format!("select i1 {}, i64 {}, i64 1", nz, a));
                            let q = self.val(&format!("udiv i64 {}, {}", r, oszto));
                            let mas = self.val(&format!("icmp ne i64 {}, {}", q, b));
                            self.val(&format!("and i1 {}, {}", nz, mas))
                        }
                    }
                } else if !f.signed && op != BinOp::Sub {
                    // két nemnegatív, legfeljebb 32 bites szám összege / szorzata előjel nélkül pontos
                    self.val(&format!("icmp ugt i64 {}, {}", r, max))
                } else {
                    let kicsi = self.val(&format!("icmp slt i64 {}, {}", r, min));
                    let nagy = self.val(&format!("icmp sgt i64 {}, {}", r, max));
                    self.val(&format!("or i1 {}, {}", kicsi, nagy))
                };
                self.hiba(&rossz, H_TULCSORDULAS, sor, [&kod, "0", "0"]);
                r
            }
            BinOp::WrapAdd | BinOp::WrapSub | BinOp::WrapMul => {
                let instr = match op {
                    BinOp::WrapAdd => "add",
                    BinOp::WrapSub => "sub",
                    _ => "mul",
                };
                let r = self.val(&format!("{} i64 {}, {}", instr, a, b));
                if f.bits == 64 {
                    return r;
                }
                let sz = self.val(&format!("trunc i64 {} to i{}", r, f.bits));
                self.val(&format!("{} i{} {} to i64", if f.signed { "sext" } else { "zext" }, f.bits, sz))
            }
            BinOp::Div | BinOp::Mod => {
                let nulla = self.val(&format!("icmp eq i64 {}, 0", b));
                self.hiba(&nulla, H_OSZTAS_NULLA, sor, ["0", "0", "0"]);
                let instr = match (op, u64_) {
                    (BinOp::Div, true) => "udiv",
                    (BinOp::Div, false) => "sdiv",
                    (_, true) => "urem",
                    (_, false) => "srem",
                };
                let r = self.val(&format!("{} i64 {}, {}", instr, a, b));
                if f.signed && op == BinOp::Div {
                    // MIN / -1 = MAX + 1 (64 biten még pontos)
                    let nagy = self.val(&format!("icmp sgt i64 {}, {}", r, max));
                    self.hiba(&nagy, H_TULCSORDULAS, sor, [&kod, "0", "0"]);
                }
                r
            }
            other => unreachable!("{:?} fix típuson", other),
        }
    }

    /// Átváltás számtípusok között, a céltípus tartományának ellenőrzésével (mint a CPU-n).
    fn atvalt(&mut self, v: &str, honnan: &Ty, hova: &Ty, sor: usize) -> String {
        let egesz = |t: &Ty| matches!(t, Ty::Int | Ty::Fixed(_));
        let u64_ = |t: &Ty| matches!(t, Ty::Fixed(f) if !f.signed && f.bits == 64);
        let elojeles = |t: &Ty| matches!(t, Ty::Int) || matches!(t, Ty::Fixed(f) if f.signed);
        let cel_kod = match hova {
            Ty::Fixed(f) => f.kod(),
            _ => 0,
        }
        .to_string();
        let hex_d = |x: f64| format!("0x{:016X}", x.to_bits());
        let hex_f = |x: f64| format!("0x{:016X}", (x as f32 as f64).to_bits());
        match (honnan, hova) {
            (h, c) if egesz(h) && egesz(c) => {
                let jelzo = (u64_(h) as i64).to_string();
                let rossz = match c {
                    Ty::Int if u64_(h) => Some(self.val(&format!("icmp slt i64 {}, 0", v))),
                    Ty::Int => None,
                    Ty::Fixed(f) if f.bits == 64 => {
                        if elojeles(h) {
                            Some(self.val(&format!("icmp slt i64 {}, 0", v)))
                        } else {
                            None
                        }
                    }
                    Ty::Fixed(f) => {
                        let (min, max) = (f.min() as i64, f.max() as i64);
                        Some(if u64_(h) {
                            self.val(&format!("icmp ugt i64 {}, {}", v, max))
                        } else {
                            let kicsi = self.val(&format!("icmp slt i64 {}, {}", v, min));
                            let nagy = self.val(&format!("icmp sgt i64 {}, {}", v, max));
                            self.val(&format!("or i1 {}, {}", kicsi, nagy))
                        })
                    }
                    _ => unreachable!(),
                };
                if let Some(r) = rossz {
                    self.hiba(&r, H_ATVALT, sor, [v, &jelzo, &cel_kod]);
                }
                v.to_string()
            }
            (h @ (Ty::Float | Ty::F32), c) if egesz(c) => {
                // nulla felé csonkít; NaN és tartományon kívül: hiba
                let f32_ = *h == Ty::F32;
                let (ft, hex): (&str, &dyn Fn(f64) -> String) = if f32_ { ("float", &hex_f) } else { ("double", &hex_d) };
                let (also_op, also, felso) = match c {
                    Ty::Int => ("oge", -9223372036854775808.0f64, 9223372036854775808.0f64),
                    Ty::Fixed(f) => {
                        let also = (f.min() - 1) as f64;
                        // f32-ben a MIN - 1 nem mindig ábrázolható: ott a MIN-től felfelé
                        if f32_ && (also as f32 as f64) != also {
                            ("oge", f.min() as f64, (f.max() + 1) as f64)
                        } else {
                            ("ogt", also, (f.max() + 1) as f64)
                        }
                    }
                    _ => unreachable!(),
                };
                let a = self.val(&format!("fcmp {} {} {}, {}", also_op, ft, v, hex(also)));
                let fe = self.val(&format!("fcmp olt {} {}, {}", ft, v, hex(felso)));
                let jo = self.val(&format!("and i1 {}, {}", a, fe));
                let rossz = self.val(&format!("xor i1 {}, true", jo));
                let (fajta, minta) = if f32_ {
                    let b32 = self.val(&format!("bitcast float {} to i32", v));
                    (H_ATVALT_F32, self.val(&format!("zext i32 {} to i64", b32)))
                } else {
                    (H_ATVALT_FLOAT, self.val(&format!("bitcast double {} to i64", v)))
                };
                self.hiba(&rossz, fajta, sor, [&minta, &cel_kod, "0"]);
                let instr = if u64_(c) { "fptoui" } else { "fptosi" };
                self.val(&format!("{} {} {} to i64", instr, ft, v))
            }
            (h, c) if egesz(h) => {
                let instr = if u64_(h) { "uitofp" } else { "sitofp" };
                self.val(&format!("{} i64 {} to {}", instr, v, ll(c)))
            }
            (Ty::Float, Ty::F32) => self.val(&format!("fptrunc double {} to float", v)),
            (Ty::F32, Ty::Float) => self.val(&format!("fpext float {} to double", v)),
            _ => v.to_string(),
        }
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
        self.body.push_str("  ");
        self.body.push_str(s);
        self.body.push('\n');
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

    fn stmt(&mut self, s: &TStmt) {
        if let TStmt::Sor(n) = s {
            self.sor = *n;
            return;
        }
        if self.terminated {
            let l = self.lab("dead");
            self.block_start(&l);
        }
        match s {
            TStmt::Sor(_) => unreachable!(),
            TStmt::Atiranyit { .. } => unreachable!("átirányítás a GPU-n (a képesség-ellenőrző kiszűri)"),
            TStmt::Store(place, v) => {
                let x = self.expr(v);
                let Root::Local(id) = place.root else { unreachable!() };
                let slot = self.slots[id].clone();
                self.line(&format!("store {} {}, ptr {}", ll(&v.ty), x, slot));
            }
            TStmt::Expr(e) => {
                self.expr(e);
            }
            TStmt::Return(None) => self.term("ret void"),
            TStmt::Return(Some(e)) => {
                let x = self.expr(e);
                self.term(&format!("ret {} {}", ll(&e.ty), x));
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
            TExprKind::Float(v) if e.ty == Ty::F32 => format!("0x{:016X}", (*v as f32 as f64).to_bits()),
            TExprKind::Float(v) => format!("0x{:016X}", v.to_bits()),
            TExprKind::Bool(v) => v.to_string(),
            TExprKind::Static(c) => match c {
                ConstVal::Int(v) | ConstVal::Fixed(v, _) => v.to_string(),
                ConstVal::Bool(v) => v.to_string(),
                ConstVal::Float(v) => format!("0x{:016X}", v.to_bits()),
                ConstVal::F32(v) => format!("0x{:016X}", (*v as f32 as f64).to_bits()),
                other => unreachable!("a képesség-ellenőrző kiszűri: {:?}", other),
            },
            TExprKind::Field(obj, k) => {
                let p = self.expr(obj);
                let mt = mezok(self.p, &obj.ty)[*k].clone();
                let q = self.val(&format!("getelementptr inbounds i64, ptr addrspace(1) {}, i64 {}", p, k));
                let raw = self.val(&format!("load i64, ptr addrspace(1) {}", q));
                let n = self.t();
                self.body.push_str(&from_bits(&n, &raw, &mt));
                n
            }
            TExprKind::Local(id) => {
                let slot = self.slots[*id].clone();
                self.val(&format!("load {}, ptr {}", ll(&e.ty), slot))
            }
            TExprKind::Unary(op, x) => {
                let v = self.expr(x);
                match (op, &x.ty) {
                    (UnOp::Neg, Ty::Float) => self.val(&format!("fneg double {}", v)),
                    (UnOp::Neg, Ty::F32) => self.val(&format!("fneg float {}", v)),
                    (UnOp::Neg, Ty::Fixed(f)) => {
                        // csak előjeles típus negálható; -MIN nem fér el
                        let f = *f;
                        let r = self.val(&format!("sub i64 0, {}", v));
                        let nagy = self.val(&format!("icmp sgt i64 {}, {}", r, f.max()));
                        let kod = f.kod().to_string();
                        self.hiba(&nagy, H_TULCSORDULAS, self.sor, [&kod, "0", "0"]);
                        r
                    }
                    (UnOp::Neg, _) => self.val(&format!("sub i64 0, {}", v)),
                    (UnOp::Not, _) => self.val(&format!("xor i1 {}, true", v)),
                }
            }
            TExprKind::Binary(op @ (BinOp::And | BinOp::Or), l, r, _) => {
                // rövidzár: a jobb oldal csak szükség esetén értékelődik ki (pl. osztás nullával)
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
            TExprKind::Binary(op, l, r, sor) => {
                let a = self.expr(l);
                let b = self.expr(r);
                if let Ty::Fixed(f) = l.ty {
                    return self.fix_binary(*op, f, &a, &b, *sor);
                }
                if l.ty == Ty::Int && matches!(op, BinOp::Div | BinOp::Mod) {
                    // mint a CPU-n: nulla osztó és MIN / -1 futásidejű hiba
                    let nulla = self.val(&format!("icmp eq i64 {}, 0", b));
                    self.hiba(&nulla, H_OSZTAS_NULLA, *sor, ["0", "0", "0"]);
                    let m1 = self.val(&format!("icmp eq i64 {}, -1", b));
                    let min = self.val(&format!("icmp eq i64 {}, {}", a, i64::MIN));
                    let tul = self.val(&format!("and i1 {}, {}", m1, min));
                    self.hiba(&tul, H_OSZTAS_TUL, *sor, ["0", "0", "0"]);
                }
                binary(self, *op, &l.ty, &a, &b)
            }
            TExprKind::Atvalt(x, sor) => {
                let v = self.expr(x);
                self.atvalt(&v, &x.ty, &e.ty, *sor)
            }
            TExprKind::Cast(x) => {
                let v = self.expr(x);
                match (&x.ty, &e.ty) {
                    (Ty::Float, Ty::Int) => self.val(&format!("fptosi double {} to i64", v)),
                    (Ty::Int, Ty::Float) => self.val(&format!("sitofp i64 {} to double", v)),
                    (Ty::Bool, Ty::Int) => self.val(&format!("zext i1 {} to i64", v)),
                    _ => unreachable!(),
                }
            }
            TExprKind::Call { func, args } => {
                let mut list = vec!["ptr %h".to_string()];
                for a in args {
                    let v = self.expr(a);
                    list.push(format!("{} {}", ll(&a.ty), v));
                }
                let call = format!("call spir_func {} {}({})", ll(&e.ty), gpu_symbol(func), list.join(", "));
                let r = if e.ty == Ty::Void {
                    self.line(&call);
                    String::new()
                } else {
                    self.val(&call)
                };
                self.hiba_utan_hivas();
                r
            }
            TExprKind::RtCall { func, args, .. } => {
                let vals: Vec<String> = args.iter().map(|a| self.expr(a)).collect();
                self.math(func, &vals)
            }
            TExprKind::Bit(op, args) => {
                let vals: Vec<String> = args.iter().map(|a| self.expr(a)).collect();
                if *op == BitOp::Szamol {
                    self.builtins.insert(crate::bitops::CTPOP_DECL.to_string());
                }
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
            other => unreachable!("az ellenőrzés kiszűri: {:?}", other),
        }
    }

    /// `math` függvények: OpenCL beépített függvények (Itanium-névkódolással), az egészekre select.
    fn math(&mut self, func: &str, v: &[String]) -> String {
        let unary: HashMap<&str, &str> = [
            ("math_gyok", "_Z4sqrtd"),
            ("math_sin", "_Z3sind"),
            ("math_cos", "_Z3cosd"),
            ("math_tan", "_Z3tand"),
            ("math_ln", "_Z3logd"),
            ("math_exp", "_Z3expd"),
            ("math_lefele", "_Z5floord"),
            ("math_felfele", "_Z4ceild"),
            ("math_kerekit", "_Z5roundd"),
            ("math_abs_float", "_Z4fabsd"),
        ]
        .into_iter()
        .collect();
        let binary_f: HashMap<&str, &str> =
            [("math_hatvany", "_Z3powdd"), ("math_min_float", "_Z4fmindd"), ("math_max_float", "_Z4fmaxdd")]
                .into_iter()
                .collect();
        if let Some(name) = unary.get(func) {
            self.builtins.insert(format!("declare spir_func double @{}(double)", name));
            return self.val(&format!("call spir_func double @{}(double {})", name, v[0]));
        }
        if let Some(name) = binary_f.get(func) {
            self.builtins.insert(format!("declare spir_func double @{}(double, double)", name));
            return self.val(&format!("call spir_func double @{}(double {}, double {})", name, v[0], v[1]));
        }
        match func {
            "math_abs_int" => {
                let neg = self.val(&format!("icmp slt i64 {}, 0", v[0]));
                let m = self.val(&format!("sub i64 0, {}", v[0]));
                self.val(&format!("select i1 {}, i64 {}, i64 {}", neg, m, v[0]))
            }
            "math_min_int" | "math_max_int" => {
                let pred = if func == "math_min_int" { "slt" } else { "sgt" };
                let c = self.val(&format!("icmp {} i64 {}, {}", pred, v[0], v[1]));
                self.val(&format!("select i1 {}, i64 {}, i64 {}", c, v[0], v[1]))
            }
            other => unreachable!("nem GPU-s math függvény: {}", other),
        }
    }
}

fn binary(e: &mut FnEmit, op: BinOp, ty: &Ty, a: &str, b: &str) -> String {
    let ipred = |op: BinOp| match op {
        BinOp::Eq => "eq",
        BinOp::Ne => "ne",
        BinOp::Lt => "slt",
        BinOp::Le => "sle",
        BinOp::Gt => "sgt",
        BinOp::Ge => "sge",
        _ => unreachable!(),
    };
    match ty {
        Ty::Int => {
            let instr = match op {
                BinOp::Add | BinOp::WrapAdd => "add",
                BinOp::Sub | BinOp::WrapSub => "sub",
                BinOp::Mul | BinOp::WrapMul => "mul",
                BinOp::Div => "sdiv",
                BinOp::Mod => "srem",
                _ => return e.val(&format!("icmp {} i64 {}, {}", ipred(op), a, b)),
            };
            e.val(&format!("{} i64 {}, {}", instr, a, b))
        }
        Ty::Float | Ty::F32 => {
            let ft = if *ty == Ty::F32 { "float" } else { "double" };
            let instr = match op {
                BinOp::Add => "fadd",
                BinOp::Sub => "fsub",
                BinOp::Mul => "fmul",
                BinOp::Div => "fdiv",
                BinOp::Mod => "frem",
                _ => {
                    let pred = match op {
                        BinOp::Eq => "oeq",
                        BinOp::Ne => "une",
                        BinOp::Lt => "olt",
                        BinOp::Le => "ole",
                        BinOp::Gt => "ogt",
                        BinOp::Ge => "oge",
                        _ => unreachable!(),
                    };
                    return e.val(&format!("fcmp {} {} {}, {}", pred, ft, a, b));
                }
            };
            e.val(&format!("{} {} {}, {}", instr, ft, a, b))
        }
        _ => e.val(&format!("icmp {} i1 {}, {}", ipred(op), a, b)),
    }
}

#[cfg(test)]
mod tests {
    use crate::typeck::tests::check_modules;

    fn err(src: &str) -> String {
        check_modules(&[("main", src)]).unwrap_err().1
    }

    #[test]
    fn valid_kernels() {
        let src = "use gpu\nuse math\nfn negyzet(x: int) -> int\n    return x * x\nfn main()\n    k := 3\n    a := gpu.map([1, 2], x => negyzet(x) + k)\n    b := gpu.map([1.0], x =>\n        y := math.gyok(x)\n        if y > 1.0\n            return y\n        return 0.0\n    )\n    c := gpu.reduce([1, 2], 0, (p, q) => p + q)\n    d := gpu.map([1], negyzet)\n";
        // a zárójelben lévő blokk-lambda nem megengedett szintaxis; külön sorokban:
        let src = src.replace("    b := gpu.map([1.0], x =>\n        y := math.gyok(x)\n        if y > 1.0\n            return y\n        return 0.0\n    )\n", "    b := gpu.map([1.0], x => math.gyok(x) * 2.0)\n");
        assert!(check_modules(&[("main", &src)]).is_ok(), "{:?}", check_modules(&[("main", &src)]).err());
    }

    #[test]
    fn invalid_kernels() {
        assert!(err("use gpu\nfn main()\n    a := gpu.map([1], x => len(string(x)))\n").contains("nem futtatható GPU-n"));
        assert!(err("use gpu\nn := 1\nfn f(x: int) -> int\n    return x + n\nfn main()\n    a := gpu.map([1], f)\n").contains("modulváltozó"));
        assert!(err("use gpu\nfn f(x: int) -> int\n    if x < 1\n        return 0\n    return f(x - 1)\nfn main()\n    a := gpu.map([1], f)\n").contains("rekurzió"));
        assert!(err("use gpu\nfn main()\n    s := \"a\"\n    a := gpu.map([1], x => len(s) + x)\n").contains("nem futtatható GPU-n"));
        assert!(err("use gpu\nfn main()\n    a := gpu.map([\"a\"], x => 1)\n").contains("szám, bool vagy rekord elemű"));
        assert!(err("use gpu\nrecord R\n    a: int\nfn main()\n    a := gpu.map([1], x => R(a: x).a)\n").contains("rekord (heapfoglalás)"));
        assert!(err("use gpu\nrecord R\n    a: int\nfn main()\n    r := R(a: 1)\n    a := gpu.map([1], x => r.a + x)\n").contains("rekordot kap el"));
        assert!(err("use gpu\nfn main()\n    a := gpu.reduce([1], 0.0, (p, q) => p + q)\n").contains("'int' várt"));
    }
}
