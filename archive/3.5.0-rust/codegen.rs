//! Kódgenerálás: típusos AST → szöveges LLVM IR.
//!
//! A bemenet már típusellenőrzött, ezért itt nincs hibakezelés.
//!
//! Típusok leképezése: int → i64, float → double, bool → i1,
//! string / lista / rekord → ptr (referenciaszámlált heap objektum, lásd `runtime/mag.c`).
//! Objektumon belül (rekordmező, listaelem) minden érték 8 bájtos helyet foglal; a bool ott i64.
//!
//! Referenciaszámlálás (ARC) szabályai:
//! - minden kifejezés kiértékelése „saját” (+1) referenciát ad; a literálok halhatatlanok,
//!   ezért azoknál nincs teendő
//! - csak olvasó műveleteknél a helyi változó kölcsönözhető (nincs retain/release)
//! - tároláskor a hely régi értéke elengedődik; a függvény kilépéskor elengedi a helyi változóit
//!   (a paramétereket is: a hívó saját referenciát ad át)
//! - módosítás (mező / listaelem írása, push, pop) előtt `aur_unique` biztosítja, hogy az
//!   objektumot senki más ne lássa (copy-on-write → értékszemantika)

use std::collections::{BTreeMap, HashMap};
use std::fmt::Write as _;

use crate::tast::*;
use crate::typeck::RET_BITS;

/// A futtatókörnyezet (C) függvényei és típusleírói.
const RUNTIME_DECLS: &str = r#"@aur_string_type = external constant i8
@aur_atom_type = external constant i8
@aur_list_int_type = external constant i8
@aur_list_float_type = external constant i8
@aur_list_f32_type = external constant i8
@aur_list_u64_type = external constant i8
@aur_result_f32_type = external constant i8
@aur_result_u64_type = external constant i8
@aur_list_bool_type = external constant i8
@aur_list_obj_type = external constant i8
@aur_closure0_type = external constant i8
@aur_result_int_type = external constant i8
@aur_result_float_type = external constant i8
@aur_result_bool_type = external constant i8
@aur_result_obj_type = external constant i8

declare ptr @aur_alloc(ptr, i64)
declare void @aur_retain(ptr)
declare void @aur_release(ptr)
declare ptr @aur_unique(ptr)
declare ptr @aur_list_new(ptr, i64)
declare void @aur_list_push(ptr, i64)
declare i64 @aur_list_pop(ptr, i64)
declare ptr @aur_list_at(ptr, i64, i64)
declare ptr @aur_list_at_b(ptr, i64, i64)
declare ptr @aur_unique_n(ptr)
declare ptr @aur_list_at_e(ptr, i64, i64)
declare void @aur_list_hatar(ptr, i64, i64) noreturn cold
declare ptr @aur_lista_kimasol(ptr, i64, i64)
declare ptr @aur_rekord_masolat(ptr)
declare void @aur_rekord_vissza(ptr, ptr)
declare ptr @aur_lista_laposit(ptr, ptr)
declare ptr @aur_par_map(ptr, ptr, ptr, ptr)
declare ptr @aur_par_filter(ptr, ptr, ptr)
declare i64 @aur_par_reduce(ptr, ptr, ptr, ptr, i64)
declare ptr @aur_str_concat(ptr, ptr)
declare ptr @aur_str_from_int(i64)
declare ptr @aur_str_from_float(double)
declare ptr @aur_str_from_bool(i64)
declare ptr @aur_str_from_obj(ptr)
declare i64 @aur_eq(ptr, ptr)
declare void @aur_print_int(i64)
declare void @aur_print_float(double)
declare void @aur_print_bool(i64)
declare void @aur_print_obj(ptr)
declare ptr @aur_task_new(ptr, i64, i64)
declare ptr @aur_task_arg(ptr, i64)
declare void @aur_task_start(ptr)
declare void @aur_task_halaszt(ptr, i64)
declare i64 @aur_await(ptr)
declare void @aur_state_lock(i64)
declare void @aur_state_unlock(i64)
declare ptr @aur_ido_var(i64)
declare void @aur_ido_utana(i64, ptr)
declare i64 @aur_ido_most()
declare ptr @aur_ido_mind(ptr, ptr)
declare ptr @aur_io_sor()
declare i64 @aur_io_atiranyit(i64, ptr, i64, i64)
declare void @aur_io_atiranyit_vissza(i64)
declare ptr @aur_fajl_olvas(ptr)
declare ptr @aur_fajl_ir(ptr, ptr)
declare i64 @aur_fajl_letezik(ptr)
declare i64 @aur_str_chars(ptr)
declare i64 @aur_str_cmp(ptr, ptr)
declare void @aur_list_remove(ptr, i64, i64)
declare void @aur_list_insert(ptr, i64, i64, i64)
declare ptr @aur_result_ok(ptr, i64)
declare ptr @aur_result_err(ptr, ptr)
declare void @aur_result_fail(ptr, i64)
declare void @aur_div_fail(i64, i64) cold noreturn
declare void @aur_task_vedett(ptr, i64)
declare void @aur_tulcsordulas(i64, i64) cold noreturn
declare ptr @aur_str_from_mutato(ptr)
declare void @aur_print_mutato(ptr)
declare void @aur_bajtok_ir(ptr, i64, i64, i64)
declare void @aur_bajtok_push(ptr, i64)
declare i64 @aur_bajtok_pop(ptr, i64)
declare void @aur_bajtok_hozzafuz(ptr, ptr)
declare ptr @aur_bajtok_concat(ptr, ptr)
declare void @aur_atvaltas_hiba(i64, i64, i64, i64) cold noreturn
declare void @aur_atvaltas_hiba_float(i64, double, i64) cold noreturn
declare void @aur_print_u64(i64)
declare void @aur_print_f32(double)
declare ptr @aur_str_from_u64(i64)
declare ptr @aur_str_from_f32(double)
declare ptr @aur_map_new(ptr)
declare ptr @aur_map_slot(ptr, i64, i64, i64)
declare void @aur_map_delete(ptr, i64)
declare ptr @aur_fajl_olvas_bajtok(ptr)
declare ptr @aur_fajl_ir_bajtok(ptr, ptr)
declare ptr @aur_io_argumentumok()
declare void @aur_io_kilep(i64)
declare ptr @aur_rendszer_indit(ptr, ptr)
declare i64 @aur_rendszer_fut(i64)
declare i64 @aur_rendszer_leallit(i64)
declare ptr @aur_rendszer_futtat(ptr, ptr)
declare ptr @aur_rendszer_kimenet(ptr, ptr)
declare i64 @llvm.ctpop.i64(i64)
declare ptr @aur_gpu_map(ptr, ptr, ptr, ptr)
declare ptr @aur_gpu_reduce(ptr, ptr, i64, ptr)
declare ptr @aur_gpu_zip(ptr, ptr, ptr, ptr, ptr, i64)
"#;

/// Objektumfejléc mérete (rc + típusleíró); utána következnek a mezők.
const HEADER: usize = 16;

/// A generált kód: a CPU-modul és – ha a program használja a `gpu` modult – a GPU-modul
/// (SPIR-V-re szánt LLVM IR). A CPU-modul a `@aur.gpu.spirv` / `@aur.gpu.spirv.len`
/// globálisokra hivatkozik, ezeket a driver adja hozzá a lefordított SPIR-V-ből.
pub struct Generated {
    pub cpu: String,
    pub gpu: Option<String>,
}

pub fn generate(program: &TProgram, source_name: &str) -> Generated {
    let mut cg = Codegen::new(program);

    // rekordok típusleírói (a futtatókörnyezet ezekből tud felszabadítani, másolni, kiírni)
    let mut types = String::new();
    for rec in &program.records {
        let name = cg.cstring(&rec.name);
        let names: Vec<String> = rec.fields.iter().map(|(n, _)| format!("ptr {}", cg.cstring(n))).collect();
        let kinds: Vec<String> = rec.fields.iter().map(|(_, t)| format!("i64 {}", kind(t))).collect();
        let sym = &rec.symbol;
        let n = rec.fields.len();
        // AUR_RECORD = 1, AUR_ENUM = 8 (a felsorolt típus változata)
        let fajta = if rec.valtozat { 8 } else { 1 };
        let _ = writeln!(types, "@\"aur.type.{sym}.names\" = private constant [{n} x ptr] [{}]", names.join(", "));
        let _ = writeln!(types, "@\"aur.type.{sym}.kinds\" = private constant [{n} x i64] [{}]", kinds.join(", "));
        let _ = writeln!(
            types,
            "@\"aur.type.{sym}\" = private constant {{ i64, ptr, i64, ptr, ptr }} {{ i64 {fajta}, ptr {name}, i64 {n}, ptr @\"aur.type.{sym}.names\", ptr @\"aur.type.{sym}.kinds\" }}"
        );
    }
    // a lapos rekordok inline listájának típusleírója: AUR_LIST, [K_INLINE], a field_names helyén
    // az elem rekordtípusa (runtime/aurela_rt.h: aur_inline_tipus)
    let lista_nev = cg.cstring("lista");
    let mut volt_inline = false;
    for (id, rec) in program.records.iter().enumerate() {
        if lapos_rekord(program, id) {
            volt_inline = true;
            let sym = &rec.symbol;
            let _ = writeln!(
                types,
                "{} = private constant {{ i64, ptr, i64, ptr, ptr }} {{ i64 2, ptr {lista_nev}, i64 1, ptr @\"aur.type.{sym}\", ptr @aur.kinds.inline }}",
                inline_lista_tipus(sym)
            );
        }
    }
    if volt_inline {
        let _ = writeln!(types, "@aur.kinds.inline = private constant [1 x i64] [i64 6]");
    }

    // modulváltozók: belső (internal) globálisok a konstans kezdőértékkel
    let mut globals = String::new();
    let zarszam = zar_sorszamok(program).iter().copied().max().map(|m| m + 1).unwrap_or(0);
    let _ = writeln!(globals, "@aur_zarszam = constant i64 {}", zarszam);
    for g in &program.globals {
        let init = cg.const_operand(&g.init);
        let _ = writeln!(globals, "{} = internal global {} {}", symbol(&g.symbol), llvm_type(&g.ty), init);
    }

    let mut functions = String::new();
    // a csak BPF-ben futó függvények (BPF-környezetet használnak) a BPF-modulba kerülnek
    for f in program.functions.iter().filter(|f| !f.csak_bpf) {
        functions.push_str(&cg.function(f));
        functions.push('\n');
        if f.is_async {
            functions.push_str(&task_body(f));
            functions.push('\n');
        }
    }
    // a helyben módosító klónok (a klón is kérhet újabbat)
    while let Some((sym, k)) = cg.helyben_kerelmek.pop() {
        let f = program.functions.iter().find(|f| f.symbol == sym).expect("ismeretlen függvény");
        cg.helyben_mod = Some(k);
        functions.push_str(&cg.function(f));
        functions.push('\n');
        cg.helyben_mod = None;
    }
    // a függvényértékként használt nevesített függvények closure-hívási illesztői
    for t in std::mem::take(&mut cg.thunks) {
        functions.push_str(&t);
        functions.push('\n');
    }

    // GPU: kernelek a GPU-modulba, hívási leírók a CPU-modulba
    let gpu = if cg.gpu_sites.is_empty() {
        None
    } else {
        let sites = std::mem::take(&mut cg.gpu_sites);
        let out = crate::gpu::emit(program, &sites);
        for (i, site) in sites.iter().enumerate() {
            let name = cg.cstring(&crate::gpu::kernel_name(i));
            let comb = if site.op == GpuOp::Reduce { format!("@\"aur.gpu.comb.{i}\"") } else { "null".into() };
            let mezoszam = |t: &Ty| match t {
                Ty::Record(id, _) => program.records[*id].fields.len(),
                _ => 0,
            };
            let (m1, m2) = (mezoszam(&site.elem), mezoszam(&site.elem2));
            let _ = writeln!(
                globals,
                "@\"aur.gpu.site.{i}\" = private constant {{ ptr, ptr, ptr, i64, i64, i64, i64, ptr, ptr, i64, i64, i64 }} {{ ptr @aur.gpu.spirv, ptr @aur.gpu.spirv.len, ptr {name}, i64 {}, i64 {}, i64 {}, i64 {}, ptr @\"aur.gpu.cpu.{i}\", ptr {comb}, i64 {}, i64 {m1}, i64 {m2} }}",
                match site.op {
                    GpuOp::Map => 0,
                    GpuOp::Reduce => 1,
                    GpuOp::Zip => 2,
                },
                kind(&site.elem),
                kind(&site.out),
                out.uses_f64[i] as i64,
                kind(&site.elem2)
            );
        }
        Some(out.ir)
    };

    let mut out = String::new();
    out.push_str("; Aurela program\n");
    // a szerkesztőnek: az extern deklarációk könyvtárai (a driver ezekből készít -l kapcsolót)
    for k in &program.konyvtarak {
        let _ = writeln!(out, "; aurela-konyvtar: {}", k);
    }
    let _ = writeln!(out, "source_filename = \"{}\"\n", escape_name(source_name));
    out.push_str(RUNTIME_DECLS);
    for d in cg.rt_decls.values() {
        out.push_str(d);
        out.push('\n');
    }
    out.push('\n');
    for s in &cg.statics {
        out.push_str(s);
        out.push('\n');
    }
    out.push_str(&types);
    out.push_str(&globals);
    out.push('\n');
    out.push_str(&functions);
    out.push('\n');
    out.push_str(TBAA_METAADAT);
    Generated { cpu: out, gpu }
}

/// Egy `par_*` hívási hely szeletfeldolgozó függvényei (a `runtime/par.c` hívja, több szálon):
/// - par_map / par_filter: `void @aur.par.N(ptr f, ptr be, ptr ki, i64 tol, i64 ig)` – a ki[j] a
///   függvény eredménye (filter: 0 / 1, a megtartás jelzője)
/// - par_reduce: `i64 @aur.par.N(ptr f, ptr be, i64 tol, i64 ig)` – a szelet összesítése az első
///   elemétől; `i64 @aur.par.comb.N(ptr f, i64 a, i64 b)` – két részeredmény összefűzése
/// A listaelem a hívott függvényé lesz (mint a soros map-nél): hivatkozásos elemnél retain.
/// `kozvetlen`: a lambda szimbóluma (közvetlen hívás, beolvasztható), különben a closure mutatója.
fn par_ciklus(index: usize, op: ListOp, elem: &Ty, out: &Ty, kozvetlen: Option<&str>) -> String {
    let ertek = |name: &str, raw: &str, t: &Ty, sajat: bool| match t {
        Ty::Int | Ty::Fixed(_) => format!("  {name} = add i64 {raw}, 0\n"),
        Ty::Float | Ty::F32 => format!("  {name} = bitcast i64 {raw} to double\n"),
        Ty::Bool => format!("  {name} = trunc i64 {raw} to i1\n"),
        _ if sajat => format!("  {name} = inttoptr i64 {raw} to ptr\n  call void @aur_retain(ptr {name})\n"),
        _ => format!("  {name} = inttoptr i64 {raw} to ptr\n"),
    };
    let bitek = |name: &str, v: &str, t: &Ty| match t {
        Ty::Int | Ty::Fixed(_) => format!("  {name} = add i64 {v}, 0\n"),
        Ty::Float | Ty::F32 => format!("  {name} = bitcast double {v} to i64\n"),
        Ty::Bool => format!("  {name} = zext i1 {v} to i64\n"),
        _ => format!("  {name} = ptrtoint ptr {v} to i64\n"),
    };
    let (fp, hivott) = match kozvetlen {
        Some(sym) => (String::new(), sym.to_string()),
        None => ("  %fpa = getelementptr inbounds i8, ptr %f, i64 16\n  %fp = load ptr, ptr %fpa\n".to_string(), "%fp".to_string()),
    };
    let t = llvm_type(elem);
    let u = llvm_type(out);
    let mut s = String::new();
    let fej = "  %j = phi i64 [ %start, %entry ], [ %j1, %loop ]\n  %c = icmp slt i64 %j, %end\n  br i1 %c, label %loop, label %done\nloop:\n";
    // a bemenő elem olvasása 64 bites mintaként (a bool lista bájtos)
    let olvas = |p: &str, raw: &str, idx: &str| {
        if *elem == Ty::Bool {
            format!("  {p} = getelementptr inbounds i8, ptr %be, i64 {idx}\n  {raw}.b = load i8, ptr {p}\n  {raw} = zext i8 {raw}.b to i64\n")
        } else {
            format!("  {p} = getelementptr inbounds i64, ptr %be, i64 {idx}\n  {raw} = load i64, ptr {p}\n")
        }
    };
    match op {
        ListOp::ParMap | ListOp::ParFilter => {
            let _ = write!(s, "define internal void @\"aur.par.{index}\"(ptr %f, ptr %be, ptr %ki, i64 %start, i64 %end) {{\nentry:\n{fp}  br label %cond\ncond:\n{fej}");
            s.push_str(&olvas("%p", "%raw", "%j"));
            s.push_str(&ertek("%x", "%raw", elem, true));
            let _ = writeln!(s, "  %r = call {u} {hivott}(ptr %f, {t} %x)");
            if op == ListOp::ParMap && *out == Ty::Bool {
                // a par_map bool eredménye bájtos lista; a par_filter jelzői 64 bitesek (par.c)
                s.push_str("  %rb = zext i1 %r to i8\n  %q = getelementptr inbounds i8, ptr %ki, i64 %j\n  store i8 %rb, ptr %q\n");
            } else {
                s.push_str(&bitek("%rb", "%r", out));
                s.push_str("  %q = getelementptr inbounds i64, ptr %ki, i64 %j\n  store i64 %rb, ptr %q\n");
            }
            s.push_str("  %j1 = add i64 %j, 1\n  br label %cond\ndone:\n  ret void\n}\n");
        }
        ListOp::ParReduce => {
            let _ = write!(s, "define internal i64 @\"aur.par.{index}\"(ptr %f, ptr %be, i64 %start, i64 %end) {{\nentry:\n{fp}");
            s.push_str(&olvas("%p0", "%raw0", "%start"));
            s.push_str(&ertek("%x0", "%raw0", elem, true));
            s.push_str("  %s1 = add i64 %start, 1\n  br label %cond\ncond:\n");
            let _ = writeln!(s, "  %acc = phi {t} [ %x0, %entry ], [ %r, %loop ]");
            s.push_str(&fej.replace("[ %start, %entry ]", "[ %s1, %entry ]"));
            s.push_str(&olvas("%p", "%raw", "%j"));
            s.push_str(&ertek("%x", "%raw", elem, true));
            let _ = writeln!(s, "  %r = call {t} {hivott}(ptr %f, {t} %acc, {t} %x)");
            s.push_str("  %j1 = add i64 %j, 1\n  br label %cond\ndone:\n");
            s.push_str(&bitek("%res", "%acc", elem));
            s.push_str("  ret i64 %res\n}\n");
            // a részeredmények saját hivatkozások: a hívott függvény átveszi őket
            let _ = write!(s, "define internal i64 @\"aur.par.comb.{index}\"(ptr %f, i64 %a, i64 %b) {{\nentry:\n{fp}");
            s.push_str(&ertek("%x", "%a", elem, false));
            s.push_str(&ertek("%y", "%b", elem, false));
            let _ = writeln!(s, "  %r = call {t} {hivott}(ptr %f, {t} %x, {t} %y)");
            s.push_str(&bitek("%rb", "%r", elem));
            s.push_str("  ret i64 %rb\n}\n");
        }
        _ => unreachable!(),
    }
    s
}

/// A CPU-s visszaesés függvényei egy GPU-hívási helyhez (a futtatókörnyezet hívja, több szálon):
/// - map: `void cpu(ptr closure, ptr be, ptr ki, i64 tol, i64 ig)` – elemenként hívja a closure-t
/// - reduce: `i64 cpu(ptr closure, ptr be, i64 tol, i64 ig)` – egy szelet összesítése;
///   `i64 comb(ptr closure, i64 a, i64 b)` – két részeredmény összefűzése
fn gpu_cpu_functions(index: usize, op: GpuOp, elem: &Ty, elem2: &Ty, out: &Ty) -> String {
    // a listaelemek 64 bites minták (az f32 is double-ként tárolódik)
    // a rekordelem a lista adatában pointer
    let conv = |name: &str, raw: &str, t: &Ty| match t {
        Ty::Int | Ty::Fixed(_) => format!("  {name} = add i64 {raw}, 0\n"),
        Ty::Float | Ty::F32 => format!("  {name} = bitcast i64 {raw} to double\n"),
        // a closure-hívás átveszi a hivatkozást: a lista eleméhez egy újat veszünk
        Ty::Record(..) => format!("  {name} = inttoptr i64 {raw} to ptr\n  call void @aur_retain(ptr {name})\n"),
        _ => format!("  {name} = trunc i64 {raw} to i1\n"),
    };
    let bits = |name: &str, v: &str, t: &Ty| match t {
        Ty::Int | Ty::Fixed(_) => format!("  {name} = add i64 {v}, 0\n"),
        Ty::Float | Ty::F32 => format!("  {name} = bitcast double {v} to i64\n"),
        _ => format!("  {name} = zext i1 {v} to i64\n"),
    };
    let t = llvm_type(elem);
    let fp = "  %fpa = getelementptr inbounds i8, ptr %f, i64 16\n  %fp = load ptr, ptr %fpa\n";
    let mut s = String::new();
    match op {
        GpuOp::Map => {
            let u = llvm_type(out);
            let _ = write!(s, "define internal void @\"aur.gpu.cpu.{index}\"(ptr %f, ptr %be, ptr %ki, i64 %start, i64 %end) {{\nentry:\n{fp}  br label %cond\ncond:\n");
            s.push_str("  %j = phi i64 [ %start, %entry ], [ %j1, %loop ]\n  %c = icmp slt i64 %j, %end\n  br i1 %c, label %loop, label %done\nloop:\n");
            s.push_str("  %p = getelementptr inbounds i64, ptr %be, i64 %j\n  %raw = load i64, ptr %p\n");
            s.push_str(&conv("%x", "%raw", elem));
            let _ = writeln!(s, "  %r = call {u} %fp(ptr %f, {t} %x)");
            s.push_str(&bits("%rb", "%r", out));
            s.push_str("  %q = getelementptr inbounds i64, ptr %ki, i64 %j\n  store i64 %rb, ptr %q\n");
            s.push_str("  %j1 = add i64 %j, 1\n  br label %cond\ndone:\n  ret void\n}\n");
        }
        GpuOp::Zip => {
            let u = llvm_type(out);
            let t2 = llvm_type(elem2);
            let _ = write!(s, "define internal void @\"aur.gpu.cpu.{index}\"(ptr %f, ptr %be, ptr %ki, i64 %start, i64 %end, ptr %be2) {{\nentry:\n{fp}  br label %cond\ncond:\n");
            s.push_str("  %j = phi i64 [ %start, %entry ], [ %j1, %loop ]\n  %c = icmp slt i64 %j, %end\n  br i1 %c, label %loop, label %done\nloop:\n");
            s.push_str("  %p = getelementptr inbounds i64, ptr %be, i64 %j\n  %raw = load i64, ptr %p\n");
            s.push_str(&conv("%x", "%raw", elem));
            s.push_str("  %p2 = getelementptr inbounds i64, ptr %be2, i64 %j\n  %raw2 = load i64, ptr %p2\n");
            s.push_str(&conv("%y", "%raw2", elem2));
            let _ = writeln!(s, "  %r = call {u} %fp(ptr %f, {t} %x, {t2} %y)");
            s.push_str(&bits("%rb", "%r", out));
            s.push_str("  %q = getelementptr inbounds i64, ptr %ki, i64 %j\n  store i64 %rb, ptr %q\n");
            s.push_str("  %j1 = add i64 %j, 1\n  br label %cond\ndone:\n  ret void\n}\n");
        }
        GpuOp::Reduce => {
            let _ = write!(s, "define internal i64 @\"aur.gpu.cpu.{index}\"(ptr %f, ptr %be, i64 %start, i64 %end) {{\nentry:\n{fp}");
            s.push_str("  %p0 = getelementptr inbounds i64, ptr %be, i64 %start\n  %raw0 = load i64, ptr %p0\n");
            s.push_str(&conv("%x0", "%raw0", elem));
            s.push_str("  %s1 = add i64 %start, 1\n  br label %cond\ncond:\n");
            let _ = writeln!(s, "  %acc = phi {t} [ %x0, %entry ], [ %r, %loop ]");
            s.push_str("  %j = phi i64 [ %s1, %entry ], [ %j1, %loop ]\n  %c = icmp slt i64 %j, %end\n  br i1 %c, label %loop, label %done\nloop:\n");
            s.push_str("  %p = getelementptr inbounds i64, ptr %be, i64 %j\n  %raw = load i64, ptr %p\n");
            s.push_str(&conv("%x", "%raw", elem));
            let _ = writeln!(s, "  %r = call {t} %fp(ptr %f, {t} %acc, {t} %x)");
            s.push_str("  %j1 = add i64 %j, 1\n  br label %cond\ndone:\n");
            s.push_str(&bits("%res", "%acc", elem));
            s.push_str("  ret i64 %res\n}\n");
            let _ = write!(s, "define internal i64 @\"aur.gpu.comb.{index}\"(ptr %f, i64 %a, i64 %b) {{\nentry:\n{fp}");
            s.push_str(&conv("%x", "%a", elem));
            s.push_str(&conv("%y", "%b", elem));
            let _ = writeln!(s, "  %r = call {t} %fp(ptr %f, {t} %x, {t} %y)");
            s.push_str(&bits("%rb", "%r", elem));
            s.push_str("  ret i64 %rb\n}\n");
        }
    }
    s
}

struct Codegen<'p> {
    program: &'p TProgram,
    /// függvényszimbólum → (paramétertípusok, visszatérési típus)
    signatures: HashMap<String, (Vec<Ty>, Ty)>,
    /// illesztőfüggvények (thunk) nevesített függvények értékként való használatához
    thunks: Vec<String>,
    /// a használt RtCall futtatókörnyezeti függvények deklarációi
    rt_decls: BTreeMap<String, String>,
    /// a program `gpu.map` / `gpu.reduce` hívási helyei
    gpu_sites: Vec<crate::gpu::Site>,
    /// a `par_*` hívási helyek száma (az illesztőfüggvények sorszáma)
    par_db: usize,
    /// az aktuális függvény azon helyi változói, amelyek objektuma igazoltan egyedi (`egyedi_jeloltek`):
    /// az írásuk előtt nem kell aur_unique
    egyedi: std::collections::HashSet<usize>,
    /// a kért helyben módosító klónok (függvény, paraméter): `@aur.<f>.helyben<k>` – a paraméterük a
    /// lapos rekord lista eleme, amely mindig egyedi (rc = 1), ezért a függvény eleji ellenőrzés kimarad
    helyben_kerelmek: Vec<(String, usize)>,
    helyben_kesz: std::collections::HashSet<(String, usize)>,
    /// a most generált függvény ilyen klón-e (és melyik paraméterre)
    helyben_mod: Option<usize>,
    /// az éppen fordított utasítás forrássora (a sorjelölőből; a hibaüzenetekhez)
    sor: usize,
    /// statikus adatok: C-szövegek, literál objektumok
    statics: Vec<String>,
    static_cache: HashMap<String, String>,

    // az éppen generált függvény állapota
    body: String,
    /// a ciklusokhoz (listafüggvények) szükséges extra veremhelyek
    extra_allocas: String,
    slots: Vec<String>,
    local_tys: Vec<Ty>,
    tmp_count: usize,
    label_count: usize,
    current_label: String,
    terminated: bool,
    is_main: bool,
    /// a függvény modulváltozót használ: az állapotzárat tartja (await alatt elengedve)
    /// a függvény által tartott modulzárak (csökkenő sorrendben felvéve)
    zarak: Vec<i64>,
    /// modulváltozó → a modulja zárjának sorszáma (a modulok függőségi sorrendjében)
    global_zar: Vec<i64>,
    /// a körülvevő ciklusok (continue-cél, break-cél) címkéi
    loops: Vec<(String, String)>,
    /// a körülvevő átirányítások: az átirányítás előtti mélység (i64 érték) – visszatéréskor
    /// (return, try) a legkülsőig kell visszaállítani
    atiranyitasok: Vec<String>,
}

impl<'p> Codegen<'p> {
    fn new(program: &'p TProgram) -> Self {
        Codegen {
            program,
            signatures: program
                .functions
                .iter()
                .map(|f| (f.symbol.clone(), (f.params.iter().map(|&p| f.locals[p].ty.clone()).collect(), f.ret.clone())))
                .collect(),
            thunks: Vec::new(),
            rt_decls: BTreeMap::new(),
            gpu_sites: Vec::new(),
            par_db: 0,
            egyedi: std::collections::HashSet::new(),
            helyben_kerelmek: Vec::new(),
            helyben_kesz: std::collections::HashSet::new(),
            helyben_mod: None,
            sor: 0,
            extra_allocas: String::new(),
            statics: Vec::new(),
            static_cache: HashMap::new(),
            body: String::new(),
            slots: Vec::new(),
            local_tys: Vec::new(),
            tmp_count: 0,
            label_count: 0,
            current_label: String::new(),
            terminated: false,
            is_main: false,
            zarak: Vec::new(),
            global_zar: zar_sorszamok(program),
            loops: Vec::new(),
            atiranyitasok: Vec::new(),
        }
    }

    // ---- alacsony szintű kibocsátás ----

    fn tmp(&mut self) -> String {
        self.tmp_count += 1;
        format!("%t{}", self.tmp_count)
    }

    fn label(&mut self, base: &str) -> String {
        self.label_count += 1;
        format!("{}.{}", base, self.label_count)
    }

    fn emit(&mut self, line: &str) {
        self.body.push_str("  ");
        self.body.push_str(line);
        self.body.push('\n');
    }

    /// Új temporális értéket kibocsátó utasítás: `%tN = <instr>`.
    fn emit_tmp(&mut self, instr: &str) -> String {
        let t = self.tmp();
        self.emit(&format!("{} = {}", t, instr));
        t
    }

    fn terminate(&mut self, line: &str) {
        self.emit(line);
        self.terminated = true;
    }

    fn start_block(&mut self, label: &str) {
        let _ = writeln!(self.body, "{}:", label);
        self.current_label = label.to_string();
        self.terminated = false;
    }

    fn retain(&mut self, v: &str) {
        self.emit(&format!("call void @aur_retain(ptr {})", v));
    }

    fn release(&mut self, v: &str) {
        self.emit(&format!("call void @aur_release(ptr {})", v));
    }

    // ---- statikus adatok ----

    /// Nullával lezárt C-szöveg (típusleírókhoz).
    /// Az ennes típusleírója (rekordfajta üres névvel; a mezőfajták szerint gyorsítótárazva).
    fn ennes_leiro(&mut self, tys: &[Ty]) -> String {
        let fajtak: Vec<i64> = tys.iter().map(kind).collect();
        let key = format!("ennes:{:?}", fajtak);
        if let Some(name) = self.static_cache.get(&key) {
            return name.clone();
        }
        let n = tys.len();
        let nev = self.cstring("");
        let nevek: Vec<String> = (0..n).map(|i| format!("ptr {}", self.cstring(&i.to_string()))).collect();
        let id = self.statics.len();
        let g = format!("@\"aur.ennes.{}\"", id);
        let kinds: Vec<String> = fajtak.iter().map(|k| format!("i64 {}", k)).collect();
        self.statics.push(format!("@\"aur.ennes.{id}.nevek\" = private constant [{n} x ptr] [{}]", nevek.join(", ")));
        self.statics.push(format!("@\"aur.ennes.{id}.fajtak\" = private constant [{n} x i64] [{}]", kinds.join(", ")));
        self.statics.push(format!(
            "{g} = private constant {{ i64, ptr, i64, ptr, ptr }} {{ i64 1, ptr {nev}, i64 {n}, ptr @\"aur.ennes.{id}.nevek\", ptr @\"aur.ennes.{id}.fajtak\" }}"
        ));
        self.static_cache.insert(key, g.clone());
        g
    }

    fn cstring(&mut self, s: &str) -> String {
        let key = format!("cstr:{}", s);
        if let Some(name) = self.static_cache.get(&key) {
            return name.clone();
        }
        let name = format!("@.cstr.{}", self.statics.len());
        self.statics.push(format!(
            "{} = private unnamed_addr constant [{} x i8] c\"{}\\00\"",
            name,
            s.len() + 1,
            encode_bytes(s)
        ));
        self.static_cache.insert(key, name.clone());
        name
    }

    /// Konstans érték IR-operandusa (statikus objektumnál a globális neve).
    fn const_operand(&mut self, c: &ConstVal) -> String {
        match c {
            ConstVal::Int(v) | ConstVal::Fixed(v, _) => v.to_string(),
            ConstVal::Float(v) | ConstVal::F32(v) => float_literal(*v),
            ConstVal::Bool(v) => v.to_string(),
            ConstVal::Func(sym, _) => self.fn_object(sym),
            _ => self.static_object(c),
        }
    }

    /// Konstans érték 8 bájtos objektumon belüli alakja (`i64 ...` vagy `ptr ...`).
    fn const_slot(&mut self, c: &ConstVal) -> String {
        match c {
            ConstVal::Int(v) | ConstVal::Fixed(v, _) => format!("i64 {}", v),
            ConstVal::Float(v) | ConstVal::F32(v) => format!("i64 {}", v.to_bits() as i64),
            ConstVal::Bool(v) => format!("i64 {}", *v as i64),
            ConstVal::Func(sym, _) => format!("ptr {}", self.fn_object(sym)),
            _ => format!("ptr {}", self.static_object(c)),
        }
    }

    /// Halhatatlan (rc = -1) statikus objektum: string-, lista- vagy rekordliterál.
    fn static_object(&mut self, c: &ConstVal) -> String {
        let key = format!("obj:{:?}", c);
        if let Some(name) = self.static_cache.get(&key) {
            return name.clone();
        }
        let def = match c {
            ConstVal::Str(s) => format!(
                "{{ i64, ptr, i64, [{} x i8] }} {{ i64 -1, ptr @aur_string_type, i64 {}, [{} x i8] c\"{}\\00\" }}",
                s.len() + 1,
                s.len(),
                s.len() + 1,
                encode_bytes(s)
            ),
            // atom: a stringgel azonos elrendezés, saját típusleíró; nevenként egy példány
            ConstVal::Atom(s) => format!(
                "{{ i64, ptr, i64, [{} x i8] }} {{ i64 -1, ptr @aur_atom_type, i64 {}, [{} x i8] c\"{}\\00\" }}",
                s.len() + 1,
                s.len(),
                s.len() + 1,
                encode_bytes(s)
            ),
            // lapos rekordok literál-listája: az elemek teljes rekordobjektumként (rc = 1) a lista
            // adatában (írás előtt a lista – rc = -1 – úgyis lemásolódik)
            ConstVal::List(elem, items) if lapos_elem(self.program, elem) && !items.is_empty() => {
                let Ty::Record(id, _) = elem else { unreachable!() };
                let desc = type_desc(&self.program.records[*id].symbol);
                let mut elemtipus = String::new();
                let mut elemek = Vec::new();
                for it in items {
                    let ConstVal::Record(_, fields) = it else { unreachable!("nem rekord a rekordlistában") };
                    let slots: Vec<String> = fields.iter().map(|f| self.const_slot(f)).collect();
                    let types: Vec<&str> = slots.iter().map(|s| s.split(' ').next().unwrap()).collect();
                    elemtipus = format!("{{ i64, ptr, {} }}", types.join(", "));
                    elemek.push(format!("{} {{ i64 1, ptr {}, {} }}", elemtipus, desc, slots.join(", ")));
                }
                let data_name = format!("@.data.{}", self.statics.len());
                self.statics.push(format!(
                    "{} = private constant [{} x {}] [{}]",
                    data_name,
                    items.len(),
                    elemtipus,
                    elemek.join(", ")
                ));
                let n = items.len();
                format!(
                    "{{ i64, ptr, i64, i64, ptr }} {{ i64 -1, ptr {}, i64 {}, i64 {}, ptr {} }}",
                    list_type_desc(self.program, elem),
                    n,
                    n,
                    data_name
                )
            }
            ConstVal::List(elem, items) => {
                let slots: Vec<String> = items.iter().map(|i| self.const_slot(i)).collect();
                let data = if items.is_empty() {
                    "null".to_string()
                } else {
                    let data_name = format!("@.data.{}", self.statics.len());
                    // a bool lista adata bájtos (`i64 0` / `i64 1` → `i8 0` / `i8 1`)
                    let (ty, slots) = if *elem == Ty::Bool {
                        ("i8", slots.iter().map(|s| s.replacen("i64", "i8", 1)).collect::<Vec<_>>())
                    } else {
                        (if elem.is_ref() { "ptr" } else { "i64" }, slots)
                    };
                    self.statics.push(format!(
                        "{} = private constant [{} x {}] [{}]",
                        data_name,
                        items.len(),
                        ty,
                        slots.join(", ")
                    ));
                    data_name
                };
                let n = items.len();
                format!(
                    "{{ i64, ptr, i64, i64, ptr }} {{ i64 -1, ptr {}, i64 {}, i64 {}, ptr {} }}",
                    list_type_desc(self.program, elem),
                    n,
                    n,
                    data
                )
            }
            ConstVal::EmptyMap(k, v) => {
                let desc = self.map_type_desc(k, v);
                format!(
                    "{{ i64, ptr, i64, i64, i64, ptr, ptr, i64 }} {{ i64 -1, ptr {}, i64 0, i64 0, i64 0, ptr null, ptr null, i64 0 }}",
                    desc
                )
            }
            ConstVal::Record(ty, fields) => {
                let Ty::Record(id, _) = ty else { unreachable!() };
                let slots: Vec<String> = fields.iter().map(|f| self.const_slot(f)).collect();
                let types: Vec<&str> = slots.iter().map(|s| s.split(' ').next().unwrap()).collect();
                format!(
                    "{{ i64, ptr, {} }} {{ i64 -1, ptr {}, {} }}",
                    types.join(", "),
                    type_desc(&self.program.records[*id].symbol),
                    slots.join(", ")
                )
            }
            _ => unreachable!("nem objektum: {:?}", c),
        };
        let name = format!("@.obj.{}", self.statics.len());
        self.statics.push(format!("{} = private global {}", name, def));
        self.static_cache.insert(key, name.clone());
        name
    }

    /// Nevesített függvény mint érték: statikus closure-objektum egy illesztőfüggvénnyel,
    /// amely a closure-hívási konvenciót (első paraméter a környezet) a sima hívásra alakítja.
    fn fn_object(&mut self, func: &str) -> String {
        let key = format!("fnobj:{}", func);
        if let Some(name) = self.static_cache.get(&key) {
            return name.clone();
        }
        let (params, ret) = self.signatures[func].clone();
        let thunk = format!("@\"aur.thunk.{}\"", escape_name(func));
        let decl: Vec<String> = params.iter().enumerate().map(|(i, t)| format!("{} %a{}", llvm_type(t), i)).collect();
        let args = decl.join(", ");
        let call = format!("call {} {}({})", llvm_type(&ret), symbol(func), args);
        let body = if ret == Ty::Void {
            format!("  {}\n  ret void\n", call)
        } else {
            format!("  %r = {}\n  ret {} %r\n", call, llvm_type(&ret))
        };
        let sep = if decl.is_empty() { "" } else { ", " };
        self.thunks.push(format!(
            "define internal {} {}(ptr %env{}{}) {{\nentry:\n{}}}\n",
            llvm_type(&ret),
            thunk,
            sep,
            args,
            body
        ));
        let name = self.closure0_object(&thunk);
        self.static_cache.insert(key, name.clone());
        name
    }

    /// Környezet nélküli, halhatatlan closure-objektum egy closure-konvenciójú függvényhez.
    fn closure0_object(&mut self, fn_symbol: &str) -> String {
        let key = format!("cl0:{}", fn_symbol);
        if let Some(name) = self.static_cache.get(&key) {
            return name.clone();
        }
        let name = format!("@.fn.{}", self.statics.len());
        self.statics.push(format!(
            "{} = private global {{ i64, ptr, ptr }} {{ i64 -1, ptr @aur_closure0_type, ptr {} }}",
            name, fn_symbol
        ));
        self.static_cache.insert(key, name.clone());
        name
    }

    /// Szótár típusleírója a kulcs és az érték fajtája szerint.
    fn map_type_desc(&mut self, k: &Ty, v: &Ty) -> String {
        let key = format!("maptype:{}:{}", kind(k), kind(v));
        if let Some(name) = self.static_cache.get(&key) {
            return name.clone();
        }
        let label = self.cstring("szotar");
        let kinds = format!("@.mapkinds.{}", self.statics.len());
        self.statics.push(format!("{} = private constant [2 x i64] [i64 {}, i64 {}]", kinds, kind(k), kind(v)));
        let name = format!("@.maptype.{}", self.statics.len());
        self.statics.push(format!(
            "{} = private constant {{ i64, ptr, i64, ptr, ptr }} {{ i64 6, ptr {}, i64 2, ptr null, ptr {} }}",
            name, label, kinds
        ));
        self.static_cache.insert(key, name.clone());
        name
    }

    /// Elkapott változókat tartalmazó closure típusleírója (a felszabadításhoz).
    fn closure_type_desc(&mut self, func: &str, captures: &[TExpr]) -> String {
        let key = format!("cltype:{}", func);
        if let Some(name) = self.static_cache.get(&key) {
            return name.clone();
        }
        let fn_name = self.cstring("fn");
        let mut kinds = vec!["i64 0".to_string()]; // a függvénymutató nem objektum
        kinds.extend(captures.iter().map(|c| format!("i64 {}", kind(&c.ty))));
        let n = kinds.len();
        let kinds_name = format!("@.clkinds.{}", self.statics.len());
        self.statics.push(format!("{} = private constant [{} x i64] [{}]", kinds_name, n, kinds.join(", ")));
        let name = format!("@\"aur.cltype.{}\"", escape_name(func));
        self.statics.push(format!(
            "{} = private constant {{ i64, ptr, i64, ptr, ptr }} {{ i64 3, ptr {}, i64 {}, ptr null, ptr {} }}",
            name, fn_name, n, kinds_name
        ));
        self.static_cache.insert(key, name.clone());
        name
    }

    // ---- függvények ----

    fn function(&mut self, f: &TFunction) -> String {
        self.body.clear();
        self.extra_allocas.clear();
        self.tmp_count = 0;
        self.label_count = 0;
        self.current_label = "entry".into();
        self.terminated = false;
        self.is_main = f.is_main;
        self.local_tys = f.locals.iter().map(|l| l.ty.clone()).collect();

        // minden változónak egy veremhely; a referencia típusúak null-lal indulnak,
        // így kilépéskor mind elengedhető (a null elengedése nem csinál semmit)
        let mut allocas = String::new();
        self.slots = f
            .locals
            .iter()
            .enumerate()
            .map(|(i, l)| {
                let slot = format!("%\"v.{}.{}\"", escape_name(&l.name), i);
                let _ = writeln!(allocas, "  {} = alloca {}", slot, llvm_type(&l.ty));
                if l.ty.is_ref() {
                    let _ = writeln!(allocas, "  store ptr null, ptr {}", slot);
                }
                slot
            })
            .collect();

        let mut param_list = Vec::new();
        if f.env.is_some() {
            param_list.push("ptr %env".to_string());
        }
        for &id in &f.params {
            let ty = llvm_type(&f.locals[id].ty);
            let incoming = format!("%\"p.{}\"", escape_name(&f.locals[id].name));
            param_list.push(format!("{} {}", ty, incoming));
            let slot = self.slots[id].clone();
            self.emit(&format!("store {} {}, ptr {}", ty, incoming, slot));
        }
        // lambda: az elkapott értékek átmásolása a környezetből saját helyi változókba
        if let Some(env) = &f.env {
            for (k, &id) in env.iter().enumerate() {
                let ty = f.locals[id].ty.clone();
                let addr = self.emit_tmp(&format!("getelementptr inbounds i8, ptr %env, i64 {}", HEADER + 8 + 8 * k));
                let v = self.load_slot(&addr, &ty);
                if ty.is_ref() {
                    self.retain(&v);
                }
                let slot = self.slots[id].clone();
                self.emit(&format!("store {} {}, ptr {}", llvm_type(&ty), v, slot));
            }
        }

        // COW-egyediség a függvény elején azokra a paraméterekre, amelyeket a törzs csak belülről ír
        // és nem ad tovább (pl. `fn leptet(p: R) -> R` – mezőírásonként egy ellenőrzés helyett egy)
        self.egyedi.clear();
        // helyben módosító klón: a k-adik paraméter a lista memóriájában élő, mindig egyedi elem
        if let Some(k) = self.helyben_mod {
            self.egyedi.insert(f.params[k]);
        }
        for id in egyedi_jeloltek(&f.body, None) {
            if f.params.contains(&id) && f.locals[id].ty.is_ref() && !self.egyedi.contains(&id) {
                self.egyedive(id);
            }
        }

        // a main előtt a modulok init blokkjai, a betöltés sorrendjében (a main zárjai előtt)
        if f.is_main {
            for init in &self.program.initek {
                self.emit(&format!("call void {}()", symbol(init)));
            }
        }

        // a használt modulváltozók moduljainak zárja, csökkenő sorszám szerint (holtpontmentes)
        let mut hasznalt = std::collections::BTreeSet::new();
        for s in &f.body {
            hasznalt_globalisok(s, &mut hasznalt);
        }
        let mut zarak: Vec<i64> = hasznalt.iter().map(|&g| self.global_zar[g]).collect();
        zarak.sort_unstable_by(|a, b| b.cmp(a));
        zarak.dedup();
        for z in &zarak {
            self.emit(&format!("call void @aur_state_lock(i64 {})", z));
        }
        self.zarak = zarak;
        self.atiranyitasok.clear();

        self.block(&f.body);

        if !self.terminated {
            self.release_locals();
            if f.ret == Ty::Void {
                self.terminate("ret void");
            } else {
                // a típusellenőrző garantálja, hogy ide nem juthat a vezérlés
                self.terminate("unreachable");
            }
        }

        // a teljes program egy LLVM modul, így a main-en kívül minden belső (internal) lehet;
        // a C main a futtatókörnyezetben van, az az Aurela main-t egy feladatban indítja
        let (linkage, ret, name) = if f.is_main {
            ("", "void", "@aur_user_main".to_string())
        } else if let Some(k) = self.helyben_mod {
            ("internal ", llvm_type(&f.ret), helyben_nev(&f.symbol, k))
        } else {
            ("internal ", llvm_type(&f.ret), symbol(&f.symbol))
        };
        format!(
            "define {}{} {}({}) {{\nentry:\n{}{}}}\n",
            linkage,
            ret,
            name,
            param_list.join(", "),
            allocas + &self.extra_allocas,
            self.body
        )
    }

    /// Kilépés előtt: minden referencia típusú helyi változó elengedése (és az állapotzáré).
    /// Visszatérés előtt: a helyi változók elengedése, az átirányítások visszaállítása és a
    /// modulzárak elengedése.
    fn release_locals(&mut self) {
        self.release_locals_kiveve(None);
    }

    /// `kiveve`: a `return x`-szel kimozgatott változó (az értéke a hívóé lesz, nem engedjük el).
    fn release_locals_kiveve(&mut self, kiveve: Option<usize>) {
        if let Some(d) = self.atiranyitasok.first().cloned() {
            self.emit(&format!("call void @aur_io_atiranyit_vissza(i64 {})", d));
        }
        for i in 0..self.slots.len() {
            if self.local_tys[i].is_ref() && Some(i) != kiveve {
                let slot = self.slots[i].clone();
                let v = self.emit_tmp(&format!("load ptr, ptr {}", slot));
                self.release(&v);
            }
        }
        for z in self.zarak.clone().iter().rev() {
            self.emit(&format!("call void @aur_state_unlock(i64 {})", z));
        }
    }

    // ---- utasítások ----

    fn block(&mut self, stmts: &[TStmt]) {
        for s in stmts {
            self.statement(s);
        }
    }

    fn statement(&mut self, stmt: &TStmt) {
        if let TStmt::Sor(n) = stmt {
            self.sor = *n;
            return;
        }
        if self.terminated {
            // `return` utáni (elérhetetlen) kód: új blokkba kerül, hogy az IR érvényes maradjon
            let dead = self.label("dead");
            self.start_block(&dead);
        }
        match stmt {
            TStmt::Sor(_) => unreachable!(),
            TStmt::Store(place, value) if athelyezheto(place, value).is_some() => {
                // áthelyezés: `x = f(x)` / `xs[i] = f(xs[i])` – az érték hivatkozásnövelés nélkül
                // kerül a hívotthoz (így az helyben módosíthat), az eredmény elengedés nélkül vissza
                let k = athelyezheto(place, value).unwrap();
                let TExprKind::Call { func, args } = &value.kind else { unreachable!() };
                let addr = self.place_addr(place, true, false);
                let kivett = self.emit_tmp(&format!("load ptr, ptr {}", addr));
                // lapos rekord lista eleme: helyben csak akkor, ha a hívott a paraméterét nem adja
                // tovább (`helyben_modosito`); különben másolat megy be, az eredmény visszamásolódik
                let inline = inline_elem_hely(self.program, place);
                let helyben = inline && self.helyben_modosito(func, k);
                let atadott = if inline && !helyben {
                    self.emit_tmp(&format!("call ptr @aur_rekord_masolat(ptr {})", kivett))
                } else {
                    kivett.clone()
                };
                let mut list = Vec::new();
                for (j, a) in args.iter().enumerate() {
                    let v = if j == k { atadott.clone() } else { self.expr(a) };
                    list.push(format!("{} {}", llvm_type(&a.ty), v));
                }
                let hivott = if helyben {
                    // a klón nem ellenőrzi a paramétert (az elem mindig egyedi), és minden ága
                    // magát a paramétert adja vissza: az eredmény maga az elem, visszaírás nem kell
                    if self.helyben_kesz.insert((func.clone(), k)) {
                        self.helyben_kerelmek.push((func.clone(), k));
                    }
                    helyben_nev(func, k)
                } else {
                    symbol(func)
                };
                let r = self.emit_tmp(&format!("call ptr {}({})", hivott, list.join(", ")));
                if helyben {
                    // (r == kivett)
                } else if inline {
                    self.emit(&format!("call void @aur_rekord_vissza(ptr {}, ptr {})", kivett, r));
                } else {
                    self.emit(&format!("store ptr {}, ptr {}", r, addr));
                }
            }
            TStmt::Store(place, value) => {
                let v = self.expr(value);
                // bool lista eleme: `xs[i] = b` (az utolsó lépés index, az érték bool)
                let bool_elem = value.ty == Ty::Bool && matches!(place.path.last(), Some(Access::Index(..)));
                let inline_elem = inline_elem_hely(self.program, place);
                let addr = self.place_addr(place, true, bool_elem);
                let in_object = !place.path.is_empty();
                if bool_elem {
                    self.store_bajt(&addr, &v);
                } else if inline_elem {
                    // lapos rekord lista eleme: a mezők bemásolása, az érték elengedése
                    let elem = self.emit_tmp(&format!("load ptr, ptr {}", addr));
                    self.emit(&format!("call void @aur_rekord_vissza(ptr {}, ptr {})", elem, v));
                } else if value.ty.is_ref() {
                    let old = self.emit_tmp(&format!("load ptr, ptr {}", addr));
                    self.emit(&format!("store ptr {}, ptr {}", v, addr));
                    self.release(&old);
                } else if in_object {
                    self.store_slot(&addr, &v, &value.ty);
                } else {
                    self.emit(&format!("store {} {}, ptr {}", llvm_type(&value.ty), v, addr));
                }
            }
            TStmt::Expr(e) => {
                let v = self.expr(e);
                if e.ty.is_ref() {
                    self.release(&v);
                }
            }
            TStmt::Atiranyit { celok, body, line } => {
                // célonként megnyitás + dup2; az első hívás adja a visszaállítás mélységét
                let mut elso: Option<String> = None;
                for (fd, hozzafuz, cel) in celok {
                    let c = self.expr(cel);
                    let d = self.emit_tmp(&format!(
                        "call i64 @aur_io_atiranyit(i64 {}, ptr {}, i64 {}, i64 {})",
                        fd, c, *hozzafuz as i64, line
                    ));
                    self.release(&c);
                    elso.get_or_insert(d);
                }
                let d = elso.expect("átirányítás cél nélkül");
                self.atiranyitasok.push(d.clone());
                self.statement(body);
                self.atiranyitasok.pop();
                if !self.terminated {
                    self.emit(&format!("call void @aur_io_atiranyit_vissza(i64 {})", d));
                }
            }
            // `return x` helyi hivatkozásos változóval: mozgatás – retain nélkül adjuk vissza, a
            // helyét kinullázzuk, így a kilépéskori elengedés kihagyja (retain + release pár, két
            // atomikus művelet helyett semmi; pl. `fn leptet(p: R) -> R … return p`)
            TStmt::Return(Some(e)) if matches!(e.kind, TExprKind::Local(id) if self.local_tys[id].is_ref()) => {
                let TExprKind::Local(id) = e.kind else { unreachable!() };
                let slot = self.slots[id].clone();
                let v = self.emit_tmp(&format!("load ptr, ptr {}", slot));
                self.release_locals_kiveve(Some(id));
                self.terminate(&format!("ret ptr {}", v));
            }
            TStmt::Return(value) => {
                let v = value.as_ref().map(|e| self.expr(e));
                self.release_locals();
                match (v, value) {
                    (Some(v), Some(e)) => self.terminate(&format!("ret {} {}", llvm_type(&e.ty), v)),
                    _ => self.terminate("ret void"),
                }
            }
            TStmt::While { cond, body } => {
                // a ciklusban csak belülről írt, tovább nem adott helyi objektumok: egyszer, előtte
                // egyedivé (`for i in 0..len(xs): xs[i] = …` – elemenkénti ellenőrzés helyett)
                let mut ujak = Vec::new();
                for id in egyedi_jeloltek(body, Some(cond)) {
                    if self.local_tys[id].is_ref() && !self.egyedi.contains(&id) {
                        self.egyedive(id);
                        ujak.push(id);
                    }
                }
                let cond_l = self.label("while.cond");
                let body_l = self.label("while.body");
                let end_l = self.label("while.end");
                self.terminate(&format!("br label %{}", cond_l));
                self.start_block(&cond_l);
                let c = self.expr(cond);
                self.terminate(&format!("br i1 {}, label %{}, label %{}", c, body_l, end_l));
                self.start_block(&body_l);
                self.loops.push((cond_l.clone(), end_l.clone()));
                self.block(body);
                self.loops.pop();
                if !self.terminated {
                    self.terminate(&format!("br label %{}", cond_l));
                }
                self.start_block(&end_l);
                // a ciklus után a változó megint megosztottá válhat
                for id in ujak {
                    self.egyedi.remove(&id);
                }
            }
            TStmt::Break => {
                let (_, end) = self.loops.last().expect("break cikluson kívül").clone();
                self.terminate(&format!("br label %{}", end));
            }
            TStmt::Continue => {
                let (cond, _) = self.loops.last().expect("continue cikluson kívül").clone();
                self.terminate(&format!("br label %{}", cond));
            }
            TStmt::If { branches, else_body } => {
                let end_l = self.label("if.end");
                for (cond, body) in branches {
                    let then_l = self.label("if.then");
                    let next_l = self.label("if.next");
                    let c = self.expr(cond);
                    self.terminate(&format!("br i1 {}, label %{}, label %{}", c, then_l, next_l));
                    self.start_block(&then_l);
                    self.block(body);
                    if !self.terminated {
                        self.terminate(&format!("br label %{}", end_l));
                    }
                    self.start_block(&next_l);
                }
                self.block(else_body);
                if !self.terminated {
                    self.terminate(&format!("br label %{}", end_l));
                }
                self.start_block(&end_l);
            }
        }
    }

    // ---- helyek (írás) ----

    /// A hely címe. Az út mentén minden objektumot egyedivé tesz (copy-on-write),
    /// és a (esetleg új) objektumot visszaírja a tartalmazó helyre.
    /// `create`: írásnál a hiányzó szótárkulcs (csak az út végén) létrejön.
    /// `bool_elem`: a hely egy bool lista eleme (az utolsó lépés index, az érték bool) – ilyenkor
    /// a cím 1 bájtos helyre mutat (`aur_list_at_b`). Bool elemen túl nem vezethet út.
    fn place_addr(&mut self, place: &TPlace, create: bool, bool_elem: bool) -> String {
        let mut addr = match place.root {
            Root::Local(id) => self.slots[id].clone(),
            Root::Global(id) => symbol(&self.program.globals[id].symbol),
        };
        let tipusok = hely_tipusok(self.program, place);
        for (n, access) in place.path.iter().enumerate() {
            let obj = self.emit_tmp(&format!("load ptr, ptr {}", addr));
            // lapos rekord lista indexe: az elem maga egy rekordobjektum a lista adatában (fejléce rc = 1);
            // a címét egy ideiglenes helyre tesszük, így a következő lépés (mező) ugyanúgy kezelheti,
            // mint egy rekordmutatót tartalmazó helyet. Az utolsó lépésnél a hívó másol (`inline_elem_hely`).
            if let (Access::Index(index, line), true) = (access, inline_lista(self.program, &tipusok[n])) {
                let igazolt = n == 0 && matches!(place.root, Root::Local(id) if self.egyedi.contains(&id));
                let lista = if igazolt {
                    obj
                } else {
                    let u = self.emit_tmp(&format!("call ptr @aur_unique(ptr {})", obj));
                    self.emit(&format!("store ptr {}, ptr {}", u, addr));
                    u
                };
                let i = self.expr(index);
                let lista_ty = tipusok[n].clone();
                let elem = self.inline_elem_cim(&lista, &lista_ty, &i, *line);
                let tmp = self.tmp();
                let _ = writeln!(self.extra_allocas, "  {} = alloca ptr", tmp);
                self.emit(&format!("store ptr {}, ptr {}", elem, tmp));
                addr = tmp;
                continue;
            }
            // az igazoltan egyedi helyi változó objektumán nem kell újra ellenőrizni (`egyedi_jeloltek`)
            let igazolt = n == 0 && matches!(place.root, Root::Local(id) if self.egyedi.contains(&id));
            let unique = if igazolt {
                obj
            } else {
                let u = self.emit_tmp(&format!("call ptr @aur_unique(ptr {})", obj));
                self.emit(&format!("store ptr {}, ptr {}", u, addr));
                u
            };
            addr = match access {
                Access::Field(idx) => self.field_addr(&unique, *idx),
                Access::Index(index, line) => {
                    let i = self.expr(index);
                    let f = if bool_elem && n == place.path.len() - 1 { "aur_list_at_b" } else { "aur_list_at" };
                    self.emit_tmp(&format!("call ptr @{}(ptr {}, i64 {}, i64 {})", f, unique, i, line))
                }
                Access::MapKey(key, line) => {
                    let k = self.expr(key);
                    let bits = self.to_bits(&k, &key.ty);
                    let create = create && n == place.path.len() - 1;
                    let a = self.emit_tmp(&format!(
                        "call ptr @aur_map_slot(ptr {}, i64 {}, i64 {}, i64 {})",
                        unique, bits, create as i64, line
                    ));
                    // a szótár saját példányt tart a kulcsból
                    if key.ty.is_ref() {
                        self.release(&k);
                    }
                    a
                }
            };
        }
        addr
    }

    /// A helyen tárolt objektum (lista) egyedivé tétele módosítás előtt.
    fn place_unique_object(&mut self, place: &TPlace) -> String {
        let addr = self.place_addr(place, false, false);
        let obj = self.emit_tmp(&format!("load ptr, ptr {}", addr));
        if place.path.is_empty() && matches!(place.root, Root::Local(id) if self.egyedi.contains(&id)) {
            return obj;
        }
        let unique = self.emit_tmp(&format!("call ptr @aur_unique(ptr {})", obj));
        self.emit(&format!("store ptr {}, ptr {}", unique, addr));
        unique
    }

    /// Lapos rekord lista elemének címe (kölcsönzött rekordobjektum): a határellenőrzés és a cím
    /// számítása itt, az IR-ben – az elemméret (fejléc + 8 × mezőszám) fordításkor ismert, így a
    /// ciklusban nincs típusleíró-olvasás (a hibaág a futtatókörnyezeté).
    fn inline_elem_cim(&mut self, lista: &str, lista_ty: &Ty, i: &str, line: usize) -> String {
        let Ty::List(e) = lista_ty else { unreachable!() };
        let Ty::Record(id, _) = e.as_ref() else { unreachable!() };
        let meret = HEADER + 8 * self.program.records[*id].fields.len();
        let len_addr = self.emit_tmp(&format!("getelementptr inbounds i8, ptr {}, i64 {}", lista, HEADER));
        let len = self.emit_tmp(&format!("load i64, ptr {}, !tbaa {}", len_addr, TBAA_LISTA_FEJ));
        let ok = self.emit_tmp(&format!("icmp ult i64 {}, {}", i, len));
        let jo_l = self.label("index.ok");
        let rossz_l = self.label("index.hiba");
        self.terminate(&format!("br i1 {}, label %{}, label %{}", ok, jo_l, rossz_l));
        self.start_block(&rossz_l);
        self.emit(&format!("call void @aur_list_hatar(ptr {}, i64 {}, i64 {})", lista, i, line));
        self.terminate("unreachable");
        self.start_block(&jo_l);
        let data_addr = self.emit_tmp(&format!("getelementptr inbounds i8, ptr {}, i64 {}", lista, HEADER + 16));
        let data = self.emit_tmp(&format!("load ptr, ptr {}, !tbaa {}", data_addr, TBAA_LISTA_FEJ));
        let off = self.emit_tmp(&format!("mul nuw nsw i64 {}, {}", i, meret));
        self.emit_tmp(&format!("getelementptr inbounds i8, ptr {}, i64 {}", data, off))
    }

    /// Menekülés-elemzés (3.6): a `func` függvény a `k`-adik paraméterét helyben módosíthatja-e úgy,
    /// hogy az el ne szökjön – ekkor a lapos rekord lista elemét (a lista memóriájában élő rekordot)
    /// közvetlenül kaphatja. Feltételek: a paramétert a törzs csak kölcsönzi (mező olvasása / írása,
    /// index, len), egészében nem írja felül, és **minden** `return` pontosan ezt a paramétert adja
    /// vissza (így a kilépés sosem engedi el, és a hívó a saját helyére kapja vissza). Nem async.
    fn helyben_modosito(&self, func: &str, k: usize) -> bool {
        let Some(f) = self.program.functions.iter().find(|f| f.symbol == func) else { return false };
        if f.is_async || f.env.is_some() || k >= f.params.len() {
            return false;
        }
        let id = f.params[k];
        if f.ret != f.locals[id].ty {
            return false;
        }
        let g = gyujt(&f.body, None);
        !g.visszaadott.is_empty()
            && g.visszaadott.iter().all(|v| *v == Some(id))
            && !g.kizart.contains(&id)
            && g.osszes.get(&id).copied().unwrap_or(0) <= g.kolcson.get(&id).copied().unwrap_or(0)
    }

    /// A helyi változó objektumának egyedivé tétele most, és felvétele az igazoltan egyediek közé.
    fn egyedive(&mut self, id: usize) {
        let slot = self.slots[id].clone();
        let obj = self.emit_tmp(&format!("load ptr, ptr {}", slot));
        let u = self.emit_tmp(&format!("call ptr @aur_unique_n(ptr {})", obj));
        self.emit(&format!("store ptr {}, ptr {}", u, slot));
        self.egyedi.insert(id);
    }

    fn field_addr(&mut self, obj: &str, idx: usize) -> String {
        self.emit_tmp(&format!("getelementptr inbounds i8, ptr {}, i64 {}", obj, HEADER + 8 * idx))
    }

    /// Érték olvasása 8 bájtos objektumhelyről.
    fn load_slot(&mut self, addr: &str, ty: &Ty) -> String {
        if *ty == Ty::Bool {
            let v = self.emit_tmp(&format!("load i64, ptr {}", addr));
            return self.emit_tmp(&format!("trunc i64 {} to i1", v));
        }
        self.emit_tmp(&format!("load {}, ptr {}{}", llvm_type(ty), addr, tbaa(ty)))
    }

    /// A bool lista eleme (1 bájt, 0 / 1) → i1.
    fn load_bajt(&mut self, addr: &str) -> String {
        let v = self.emit_tmp(&format!("load i8, ptr {}", addr));
        self.emit_tmp(&format!("trunc i8 {} to i1", v))
    }

    /// i1 → a bool lista eleme (1 bájt).
    fn store_bajt(&mut self, addr: &str, v: &str) {
        let w = self.emit_tmp(&format!("zext i1 {} to i8", v));
        self.emit(&format!("store i8 {}, ptr {}", w, addr));
    }

    /// Érték írása 8 bájtos objektumhelyre.
    fn store_slot(&mut self, addr: &str, v: &str, ty: &Ty) {
        if *ty == Ty::Bool {
            let w = self.emit_tmp(&format!("zext i1 {} to i64", v));
            self.emit(&format!("store i64 {}, ptr {}", w, addr));
        } else {
            self.emit(&format!("store {} {}, ptr {}{}", llvm_type(ty), v, addr, tbaa(ty)));
        }
    }

    /// Érték → 64 bites minta (listaelemként való tároláshoz).
    fn to_bits(&mut self, v: &str, ty: &Ty) -> String {
        match ty {
            Ty::Int | Ty::Fixed(_) => v.to_string(),
            Ty::Float | Ty::F32 => self.emit_tmp(&format!("bitcast double {} to i64", v)),
            Ty::Bool => self.emit_tmp(&format!("zext i1 {} to i64", v)),
            _ => self.emit_tmp(&format!("ptrtoint ptr {} to i64", v)),
        }
    }

    fn from_bits(&mut self, bits: &str, ty: &Ty) -> String {
        match ty {
            Ty::Int | Ty::Fixed(_) => bits.to_string(),
            Ty::Float | Ty::F32 => self.emit_tmp(&format!("bitcast i64 {} to double", bits)),
            Ty::Bool => self.emit_tmp(&format!("trunc i64 {} to i1", bits)),
            _ => self.emit_tmp(&format!("inttoptr i64 {} to ptr", bits)),
        }
    }

    // ---- kifejezések ----

    /// Csak olvasáshoz: helyi változót retain nélkül ad vissza.
    /// A második érték jelzi, hogy használat után el kell-e engedni (`drop_temp`).
    fn expr_borrowed(&mut self, e: &TExpr) -> (String, bool) {
        if let TExprKind::Local(id) = &e.kind {
            let slot = self.slots[*id].clone();
            let v = self.emit_tmp(&format!("load {}, ptr {}", llvm_type(&e.ty), slot));
            return (v, false);
        }
        let v = self.expr(e);
        (v, e.ty.is_ref())
    }

    fn drop_temp(&mut self, v: &str, owned: bool) {
        if owned {
            self.release(v);
        }
    }

    /// Kiértékeli a kifejezést, és visszaadja az IR-operandust. Referencia típusnál
    /// az eredmény saját (+1) referencia. `semmi` típusú kifejezésnél üres szöveg.
    fn expr(&mut self, e: &TExpr) -> String {
        match &e.kind {
            TExprKind::Bpf(..) => unreachable!("BPF-művelet natív kódban (a képesség-ellenőrző kiszűri)"),
            TExprKind::Int(v) => v.to_string(),
            TExprKind::Float(v) => float_literal(*v),
            TExprKind::Bool(v) => v.to_string(),
            // halhatatlan statikus objektumok: nem kell retain
            TExprKind::Str(s) => self.static_object(&ConstVal::Str(s.clone())),
            TExprKind::Static(c) => self.static_object(c),
            TExprKind::Local(id) => {
                let slot = self.slots[*id].clone();
                let v = self.emit_tmp(&format!("load {}, ptr {}", llvm_type(&e.ty), slot));
                if e.ty.is_ref() {
                    self.retain(&v);
                }
                v
            }
            TExprKind::Global(id) => {
                let sym = symbol(&self.program.globals[*id].symbol);
                let v = self.emit_tmp(&format!("load {}, ptr {}", llvm_type(&e.ty), sym));
                if e.ty.is_ref() {
                    self.retain(&v);
                }
                v
            }
            TExprKind::Unary(op, inner) => {
                let v = self.expr(inner);
                match (op, &inner.ty) {
                    (UnOp::Neg, Ty::Float | Ty::F32) => self.emit_tmp(&format!("fneg double {}", v)),
                    (UnOp::Neg, Ty::Fixed(f)) => {
                        // csak előjeles típus negálható; -MIN nem fér el a típusban
                        let f = *f;
                        let r = self.emit_tmp(&format!("sub i64 0, {}", v));
                        let nagy = self.emit_tmp(&format!("icmp sgt i64 {}, {}", r, f.max()));
                        let hivas = format!("call void @aur_tulcsordulas(i64 {}, i64 {})", self.sor, f.kod());
                        self.hibaag(&nagy, &hivas);
                        r
                    }
                    (UnOp::Neg, _) => self.emit_tmp(&format!("sub i64 0, {}", v)),
                    (UnOp::Not, _) => self.emit_tmp(&format!("xor i1 {}, true", v)),
                }
            }
            TExprKind::Binary(op @ (BinOp::And | BinOp::Or), l, r, _) => self.logical(*op, l, r),
            TExprKind::Binary(op, l, r, _) if l.ty.is_ref() => {
                let (lv, lo) = self.expr_borrowed(l);
                let (rv, ro) = self.expr_borrowed(r);
                let result = match op {
                    BinOp::Add if l.ty == Ty::Bajtok => {
                        self.emit_tmp(&format!("call ptr @aur_bajtok_concat(ptr {}, ptr {})", lv, rv))
                    }
                    BinOp::Add => self.emit_tmp(&format!("call ptr @aur_str_concat(ptr {}, ptr {})", lv, rv)),
                    BinOp::Lt | BinOp::Le | BinOp::Gt | BinOp::Ge => {
                        let c = self.emit_tmp(&format!("call i64 @aur_str_cmp(ptr {}, ptr {})", lv, rv));
                        self.emit_tmp(&format!("icmp {} i64 {}, 0", int_predicate(*op), c))
                    }
                    BinOp::Eq | BinOp::Ne => {
                        let eq = self.emit_tmp(&format!("call i64 @aur_eq(ptr {}, ptr {})", lv, rv));
                        let pred = if *op == BinOp::Eq { "ne" } else { "eq" };
                        self.emit_tmp(&format!("icmp {} i64 {}, 0", pred, eq))
                    }
                    other => unreachable!("{:?} referencia típuson", other),
                };
                self.drop_temp(&lv, lo);
                self.drop_temp(&rv, ro);
                result
            }
            TExprKind::Binary(op, l, r, line) => {
                let lv = self.expr(l);
                let rv = self.expr(r);
                if let Ty::Fixed(f) = l.ty {
                    return self.fix_binary(*op, f, &lv, &rv, *line);
                }
                if l.ty == Ty::F32 {
                    return self.f32_binary(*op, &lv, &rv);
                }
                if l.ty == Ty::Int && matches!(op, BinOp::Div | BinOp::Mod) {
                    self.int_div_check(&lv, &rv, *line);
                }
                self.binary(*op, &l.ty, &lv, &rv)
            }
            TExprKind::KulsoHivas { nev, args } => self.kulso_hivas(nev, args, &e.ty),
            TExprKind::Atvalt(inner, line) => {
                let v = self.expr(inner);
                self.atvalt(&v, &inner.ty, &e.ty, *line)
            }
            TExprKind::Cast(inner) => {
                if e.ty == Ty::Str {
                    return self.to_string(inner);
                }
                let v = self.expr(inner);
                let instr = match (&inner.ty, &e.ty) {
                    (Ty::Float, Ty::Int) => format!("fptosi double {} to i64", v),
                    (Ty::Int, Ty::Float) => format!("sitofp i64 {} to double", v),
                    (Ty::Bool, Ty::Int) => format!("zext i1 {} to i64", v),
                    (from, to) => unreachable!("nem támogatott konverzió: {:?} -> {:?}", from, to),
                };
                self.emit_tmp(&instr)
            }
            TExprKind::Call { func, args } => {
                let mut list = Vec::new();
                for a in args {
                    let v = self.expr(a);
                    list.push(format!("{} {}", llvm_type(&a.ty), v));
                }
                let call = format!("call {} {}({})", llvm_type(&e.ty), symbol(func), list.join(", "));
                if e.ty == Ty::Void {
                    self.emit(&call);
                    String::new()
                } else {
                    self.emit_tmp(&call)
                }
            }
            TExprKind::Print(inner) => {
                match &inner.ty {
                    Ty::Fixed(f) if !f.signed && f.bits == 64 => {
                        let v = self.expr(inner);
                        self.emit(&format!("call void @aur_print_u64(i64 {})", v));
                    }
                    Ty::Int | Ty::Fixed(_) => {
                        let v = self.expr(inner);
                        self.emit(&format!("call void @aur_print_int(i64 {})", v));
                    }
                    Ty::F32 => {
                        let v = self.expr(inner);
                        self.emit(&format!("call void @aur_print_f32(double {})", v));
                    }
                    Ty::Mutato => {
                        let v = self.expr(inner);
                        self.emit(&format!("call void @aur_print_mutato(ptr {})", v));
                    }
                    Ty::Float => {
                        let v = self.expr(inner);
                        self.emit(&format!("call void @aur_print_float(double {})", v));
                    }
                    Ty::Bool => {
                        let v = self.expr(inner);
                        let w = self.emit_tmp(&format!("zext i1 {} to i64", v));
                        self.emit(&format!("call void @aur_print_bool(i64 {})", w));
                    }
                    _ => {
                        let (v, owned) = self.expr_borrowed(inner);
                        self.emit(&format!("call void @aur_print_obj(ptr {})", v));
                        self.drop_temp(&v, owned);
                    }
                }
                String::new()
            }
            TExprKind::Tuple(tagok) => {
                let tys: Vec<Ty> = tagok.iter().map(|t| t.ty.clone()).collect();
                let desc = self.ennes_leiro(&tys);
                let obj = self.emit_tmp(&format!("call ptr @aur_alloc(ptr {}, i64 {})", desc, HEADER + 8 * tagok.len()));
                for (i, f) in tagok.iter().enumerate() {
                    let v = self.expr(f);
                    let addr = self.field_addr(&obj, i);
                    self.store_slot(&addr, &v, &f.ty);
                }
                obj
            }
            TExprKind::Record(id, fields) => {
                let size = HEADER + 8 * fields.len();
                let desc = type_desc(&self.program.records[*id].symbol);
                let obj = self.emit_tmp(&format!("call ptr @aur_alloc(ptr {}, i64 {})", desc, size));
                for (i, f) in fields.iter().enumerate() {
                    let v = self.expr(f);
                    let addr = self.field_addr(&obj, i);
                    self.store_slot(&addr, &v, &f.ty);
                }
                obj
            }
            TExprKind::List(items) => {
                let Ty::List(elem) = &e.ty else { unreachable!() };
                if items.is_empty() {
                    // üres lista: statikus, halhatatlan objektum (az első push-nál a COW másol)
                    return self.static_object(&ConstVal::List(elem.as_ref().clone(), Vec::new()));
                }
                let list = self.emit_tmp(&format!(
                    "call ptr @aur_list_new(ptr {}, i64 {})",
                    list_type_desc(self.program, elem),
                    items.len()
                ));
                for item in items {
                    let v = self.expr(item);
                    let bits = self.to_bits(&v, elem);
                    self.emit(&format!("call void @aur_list_push(ptr {}, i64 {})", list, bits));
                }
                list
            }
            TExprKind::Map(entries) => {
                let Ty::Map(kt, vt) = &e.ty else { unreachable!() };
                if entries.is_empty() {
                    // üres szótár: statikus, halhatatlan objektum (az első íráskor a COW másol)
                    return self.static_object(&ConstVal::EmptyMap(kt.as_ref().clone(), vt.as_ref().clone()));
                }
                let desc = self.map_type_desc(kt, vt);
                let map = self.emit_tmp(&format!("call ptr @aur_map_new(ptr {})", desc));
                for (k, v) in entries {
                    let (kv, ko) = self.expr_borrowed(k);
                    let kb = self.to_bits(&kv, &k.ty);
                    let vv = self.expr(v);
                    let vb = self.to_bits(&vv, &v.ty);
                    let addr = self.emit_tmp(&format!("call ptr @aur_map_slot(ptr {}, i64 {}, i64 1, i64 0)", map, kb));
                    // ismétlődő kulcsnál a korábbi érték elengedése
                    let old = self.emit_tmp(&format!("load i64, ptr {}", addr));
                    self.emit(&format!("store i64 {}, ptr {}", vb, addr));
                    if v.ty.is_ref() {
                        let p = self.emit_tmp(&format!("inttoptr i64 {} to ptr", old));
                        self.release(&p);
                    }
                    self.drop_temp(&kv, ko);
                }
                map
            }
            TExprKind::MapGet(map, key, line) => {
                let (m, mo) = self.expr_borrowed(map);
                let (k, ko) = self.expr_borrowed(key);
                let kb = self.to_bits(&k, &key.ty);
                let addr = self.emit_tmp(&format!("call ptr @aur_map_slot(ptr {}, i64 {}, i64 0, i64 {})", m, kb, line));
                let v = self.load_slot(&addr, &e.ty);
                if e.ty.is_ref() {
                    self.retain(&v);
                }
                self.drop_temp(&k, ko);
                self.drop_temp(&m, mo);
                v
            }
            TExprKind::Field(base, idx) => {
                // `ps[i].x` lapos rekord listán: a mező közvetlenül a lista adatából (az elem címe
                // kölcsönzött, csak erre az egy olvasásra él)
                let (b, owned) = match &base.kind {
                    TExprKind::Index(lista, index, line) if inline_lista(self.program, &lista.ty) => {
                        let (l, l_owned) = self.expr_borrowed(lista);
                        let i = self.expr(index);
                        let elem = self.inline_elem_cim(&l, &lista.ty, &i, *line);
                        if l_owned {
                            // ideiglenes lista: a mezőt előbb ki kell olvasni, utána engedhető el
                            let addr = self.field_addr(&elem, *idx);
                            let v = self.load_slot(&addr, &e.ty);
                            self.release(&l);
                            return v;
                        }
                        (elem, false)
                    }
                    _ => self.expr_borrowed(base),
                };
                let addr = self.field_addr(&b, *idx);
                let v = self.load_slot(&addr, &e.ty);
                if e.ty.is_ref() {
                    self.retain(&v);
                }
                self.drop_temp(&b, owned);
                v
            }
            // lapos rekord lista: az elem értékként saját másolat (a lista memóriájára mutató pointer
            // nem mehet tovább – a lista átméretezésekor vagy felszabadításakor érvénytelen lenne)
            TExprKind::Index(base, index, line) if inline_lista(self.program, &base.ty) => {
                let (b, owned) = self.expr_borrowed(base);
                let i = self.expr(index);
                let elem = self.inline_elem_cim(&b, &base.ty, &i, *line);
                let v = self.emit_tmp(&format!("call ptr @aur_rekord_masolat(ptr {})", elem));
                self.drop_temp(&b, owned);
                v
            }
            TExprKind::Index(base, index, line) if base.ty == Ty::List(Box::new(Ty::Bool)) => {
                // bool lista: elemenként egy bájt
                let (b, owned) = self.expr_borrowed(base);
                let i = self.expr(index);
                let addr = self.emit_tmp(&format!("call ptr @aur_list_at_b(ptr {}, i64 {}, i64 {})", b, i, line));
                let v = self.load_bajt(&addr);
                self.drop_temp(&b, owned);
                v
            }
            TExprKind::Index(base, index, line) => {
                let (b, owned) = self.expr_borrowed(base);
                let i = self.expr(index);
                let addr = self.emit_tmp(&format!("call ptr @aur_list_at(ptr {}, i64 {}, i64 {})", b, i, line));
                let v = self.load_slot(&addr, &e.ty);
                if e.ty.is_ref() {
                    self.retain(&v);
                }
                self.drop_temp(&b, owned);
                v
            }
            TExprKind::Len(inner) if inner.ty == Ty::Str => {
                // a string hossza karakterben (UTF-8)
                let (b, owned) = self.expr_borrowed(inner);
                let v = self.emit_tmp(&format!("call i64 @aur_str_chars(ptr {})", b));
                self.drop_temp(&b, owned);
                v
            }
            TExprKind::Len(inner) => {
                // a lista hossza a fejléc után, a 16. bájttól van
                let (b, owned) = self.expr_borrowed(inner);
                let addr = self.emit_tmp(&format!("getelementptr inbounds i8, ptr {}, i64 {}", b, HEADER));
                let v = self.emit_tmp(&format!("load i64, ptr {}", addr));
                self.drop_temp(&b, owned);
                v
            }
            TExprKind::Push(place, value) => {
                let v = self.expr(value);
                let bits = self.to_bits(&v, &value.ty);
                let list = self.place_unique_object(place);
                self.emit(&format!("call void @aur_list_push(ptr {}, i64 {})", list, bits));
                String::new()
            }
            TExprKind::Pop(place, line) => {
                let list = self.place_unique_object(place);
                let bits = self.emit_tmp(&format!("call i64 @aur_list_pop(ptr {}, i64 {})", list, line));
                self.from_bits(&bits, &e.ty)
            }
            // halhatatlan statikus objektum: nem kell retain
            TExprKind::FnRef(func) => self.fn_object(func),
            TExprKind::Closure { func, captures } => {
                if captures.is_empty() {
                    return self.closure0_object(&symbol(func));
                }
                let desc = self.closure_type_desc(func, captures);
                let size = HEADER + 8 + 8 * captures.len();
                let obj = self.emit_tmp(&format!("call ptr @aur_alloc(ptr {}, i64 {})", desc, size));
                let fp = self.emit_tmp(&format!("getelementptr inbounds i8, ptr {}, i64 {}", obj, HEADER));
                self.emit(&format!("store ptr {}, ptr {}", symbol(func), fp));
                for (k, c) in captures.iter().enumerate() {
                    let v = self.expr(c);
                    let addr = self.emit_tmp(&format!("getelementptr inbounds i8, ptr {}, i64 {}", obj, HEADER + 8 + 8 * k));
                    self.store_slot(&addr, &v, &c.ty);
                }
                obj
            }
            TExprKind::CallValue { callee, args } => {
                let (c, owned) = self.expr_borrowed(callee);
                let mut list = vec![format!("ptr {}", c)];
                for a in args {
                    let v = self.expr(a);
                    list.push(format!("{} {}", llvm_type(&a.ty), v));
                }
                let result = self.call_closure(&c, &list, &e.ty);
                self.drop_temp(&c, owned);
                result
            }
            TExprKind::ListOp { op, list, func, init, .. } if op.parhuzamos() => self.par_op(*op, list, func, init.as_deref(), &e.ty),
            TExprKind::ListOp { op, list, func, init, .. } => self.list_op(*op, list, func, init.as_deref(), &e.ty),
            TExprKind::RtCall { func, args, bits } => self.rt_call(func, args, *bits, &e.ty),
            TExprKind::Bit(op, args) => {
                let vals: Vec<String> = args.iter().map(|a| self.expr(a)).collect();
                let mut out = String::new();
                let result = crate::bitops::emit(*op, &vals, &mut || self.tmp(), &mut out);
                self.body.push_str(&out);
                result
            }
            TExprKind::Gpu { op, list, func, init, site: (_, hivas_pos) } => {
                let hivas_sor = hivas_pos.line;
                let Ty::List(elem) = &list.ty else { unreachable!() };
                let elem = elem.as_ref().clone();
                let elem2 = match (op, init) {
                    (GpuOp::Zip, Some(l2)) => match &l2.ty {
                        Ty::List(t) => t.as_ref().clone(),
                        _ => unreachable!(),
                    },
                    _ => elem.clone(),
                };
                let out = match (op, &e.ty) {
                    (GpuOp::Map | GpuOp::Zip, Ty::Task(t)) => match t.as_ref() {
                        Ty::List(u) => u.as_ref().clone(),
                        _ => unreachable!(),
                    },
                    _ => elem.clone(),
                };
                let index = self.gpu_sites.len();
                self.thunks.push(gpu_cpu_functions(index, *op, &elem, &elem2, &out));
                self.gpu_sites.push(crate::gpu::Site {
                    op: *op,
                    func: crate::gpu::kernel_symbol(func).to_string(),
                    elem: elem.clone(),
                    elem2: elem2.clone(),
                    out: out.clone(),
                });
                // a lista és a closure tulajdonjoga a futtatókörnyezetre száll
                let l = self.expr(list);
                // reduce: a kezdőérték mintája; zip: a második lista (tulajdonjoggal)
                let init_bits = init.as_ref().map(|i| {
                    let v = self.expr(i);
                    if *op == GpuOp::Zip { v } else { self.to_bits(&v, &i.ty) }
                });
                let f = self.expr(func);
                let site = format!("@\"aur.gpu.site.{}\"", index);
                match op {
                    GpuOp::Map => self.emit_tmp(&format!(
                        "call ptr @aur_gpu_map(ptr {}, ptr {}, ptr {}, ptr {})",
                        site,
                        l,
                        f,
                        list_type_desc(self.program, &out)
                    )),
                    GpuOp::Zip => self.emit_tmp(&format!(
                        "call ptr @aur_gpu_zip(ptr {}, ptr {}, ptr {}, ptr {}, ptr {}, i64 {})",
                        site,
                        l,
                        init_bits.unwrap(),
                        f,
                        list_type_desc(self.program, &out),
                        hivas_sor
                    )),
                    GpuOp::Reduce => self.emit_tmp(&format!(
                        "call ptr @aur_gpu_reduce(ptr {}, ptr {}, i64 {}, ptr {})",
                        site,
                        l,
                        init_bits.unwrap(),
                        f
                    )),
                }
            }
            TExprKind::MakeOk(value) => {
                let Ty::Fallible(inner, _) = &e.ty else { unreachable!() };
                let bits = match value {
                    Some(v) => {
                        let x = self.expr(v);
                        self.to_bits(&x, &v.ty)
                    }
                    None => "0".to_string(),
                };
                self.emit_tmp(&format!("call ptr @aur_result_ok(ptr {}, i64 {})", result_type_desc(inner), bits))
            }
            TExprKind::MakeErr(msg) => {
                let Ty::Fallible(inner, _) = &e.ty else { unreachable!() };
                let m = self.expr(msg);
                self.emit_tmp(&format!("call ptr @aur_result_err(ptr {}, ptr {})", result_type_desc(inner), m))
            }
            TExprKind::Try { inner, in_main, line } => {
                let r = self.expr(inner);
                let ok = self.result_is_ok(&r);
                let ok_l = self.label("try.ok");
                let err_l = self.label("try.err");
                self.terminate(&format!("br i1 {}, label %{}, label %{}", ok, ok_l, err_l));
                self.start_block(&err_l);
                if *in_main {
                    self.emit(&format!("call void @aur_result_fail(ptr {}, i64 {})", r, line));
                    self.terminate("unreachable");
                } else {
                    // a hibaértéket változatlanul adjuk tovább (a T! elrendezése T-től független)
                    self.release_locals();
                    self.terminate(&format!("ret ptr {}", r));
                }
                self.start_block(&ok_l);
                self.result_take_value(&r, &e.ty)
            }
            TExprKind::Else { value, err_local, handler } => self.else_expr(value, *err_local, handler, &e.ty),
            TExprKind::ListMut { op, place, args, line } => {
                let vals: Vec<String> = args.iter().map(|a| self.expr(a)).collect();
                match op {
                    ListMut::Torol => {
                        let list = self.place_unique_object(place);
                        self.emit(&format!("call void @aur_list_remove(ptr {}, i64 {}, i64 {})", list, vals[0], line));
                    }
                    ListMut::MapTorol => {
                        let bits = self.to_bits(&vals[0], &args[0].ty);
                        let map = self.place_unique_object(place);
                        self.emit(&format!("call void @aur_map_delete(ptr {}, i64 {})", map, bits));
                        if args[0].ty.is_ref() {
                            self.release(&vals[0]);
                        }
                    }
                    ListMut::Beszur => {
                        let bits = self.to_bits(&vals[1], &args[1].ty);
                        let list = self.place_unique_object(place);
                        self.emit(&format!(
                            "call void @aur_list_insert(ptr {}, i64 {}, i64 {}, i64 {})",
                            list, vals[0], bits, line
                        ));
                    }
                    ListMut::BajtIr => {
                        let b = self.place_unique_object(place);
                        self.emit(&format!("call void @aur_bajtok_ir(ptr {}, i64 {}, i64 {}, i64 {})", b, vals[0], vals[1], line));
                    }
                    ListMut::BajtPush => {
                        let b = self.place_unique_object(place);
                        self.emit(&format!("call void @aur_bajtok_push(ptr {}, i64 {})", b, vals[0]));
                    }
                    ListMut::BajtPop => {
                        let b = self.place_unique_object(place);
                        return self.emit_tmp(&format!("call i64 @aur_bajtok_pop(ptr {}, i64 {})", b, line));
                    }
                    ListMut::BajtHozzafuz => {
                        let b = self.place_unique_object(place);
                        self.emit(&format!("call void @aur_bajtok_hozzafuz(ptr {}, ptr {})", b, vals[0]));
                        self.release(&vals[0]);
                    }
                }
                String::new()
            }
            TExprKind::Spawn { func, args, vedett, halasztott } => {
                let Ty::Task(ret) = &e.ty else { unreachable!() };
                let task = self.emit_tmp(&format!(
                    "call ptr @aur_task_new(ptr @\"aur.taskbody.{}\", i64 {}, i64 {})",
                    escape_name(func),
                    args.len(),
                    kind(ret)
                ));
                if let Some(mod_) = vedett {
                    self.emit(&format!("call void @aur_task_vedett(ptr {}, i64 {})", task, mod_));
                }
                for (i, a) in args.iter().enumerate() {
                    let v = self.expr(a);
                    let bits = self.to_bits(&v, &a.ty);
                    let slot = self.emit_tmp(&format!("call ptr @aur_task_arg(ptr {}, i64 {})", task, i));
                    self.emit(&format!("store i64 {}, ptr {}", bits, slot));
                }
                if *halasztott {
                    // az objektum-argumentumok maszkja: ha a feladat sosem indul el, ezeket kell elengedni
                    let maszk = args.iter().enumerate().filter(|(i, a)| *i < 64 && a.ty.is_ref()).fold(0u64, |m, (i, _)| m | (1u64 << i));
                    self.emit(&format!("call void @aur_task_halaszt(ptr {}, i64 {})", task, maszk as i64));
                } else {
                    self.emit(&format!("call void @aur_task_start(ptr {})", task));
                }
                task
            }
            TExprKind::Await(inner) => {
                let (t, owned) = self.expr_borrowed(inner);
                let bits = self.emit_tmp(&format!("call i64 @aur_await(ptr {})", t));
                let v = if e.ty == Ty::Void {
                    String::new()
                } else {
                    // a feladat megtartja a saját példányát, a kifejezés saját referenciát kap
                    let v = self.from_bits(&bits, &e.ty);
                    if e.ty.is_ref() {
                        self.retain(&v);
                    }
                    v
                };
                self.drop_temp(&t, owned);
                v
            }
            TExprKind::Builtin(b, args) => {
                // az argumentumok tulajdonjoga a futtatókörnyezetre száll
                let vals: Vec<String> = args.iter().map(|a| self.expr(a)).collect();
                let call = match b {
                    Builtin::IoSor => "call ptr @aur_io_sor()".to_string(),
                    Builtin::IdoVar => format!("call ptr @aur_ido_var(i64 {})", vals[0]),
                    Builtin::IdoUtana => {
                        self.emit(&format!("call void @aur_ido_utana(i64 {}, ptr {})", vals[0], vals[1]));
                        return String::new();
                    }
                    Builtin::IdoMost => "call i64 @aur_ido_most()".to_string(),
                    Builtin::IdoMind => {
                        let Ty::Task(list) = &e.ty else { unreachable!() };
                        let Ty::List(elem) = list.as_ref() else { unreachable!() };
                        format!("call ptr @aur_ido_mind(ptr {}, ptr {})", vals[0], list_type_desc(self.program, elem))
                    }
                    Builtin::FajlOlvas => format!("call ptr @aur_fajl_olvas(ptr {})", vals[0]),
                    Builtin::FajlIr => format!("call ptr @aur_fajl_ir(ptr {}, ptr {})", vals[0], vals[1]),
                    Builtin::FajlOlvasBajtok => format!("call ptr @aur_fajl_olvas_bajtok(ptr {})", vals[0]),
                    Builtin::FajlIrBajtok => format!("call ptr @aur_fajl_ir_bajtok(ptr {}, ptr {})", vals[0], vals[1]),
                    Builtin::IoArgumentumok => "call ptr @aur_io_argumentumok()".to_string(),
                    Builtin::IoKilep => {
                        self.emit(&format!("call void @aur_io_kilep(i64 {})", vals[0]));
                        return String::new();
                    }
                    Builtin::RendszerIndit => format!("call ptr @aur_rendszer_indit(ptr {}, ptr {})", vals[0], vals[1]),
                    Builtin::RendszerFuttat => format!("call ptr @aur_rendszer_futtat(ptr {}, ptr {})", vals[0], vals[1]),
                    Builtin::RendszerKimenet => format!("call ptr @aur_rendszer_kimenet(ptr {}, ptr {})", vals[0], vals[1]),
                    Builtin::RendszerFut | Builtin::RendszerLeallit => {
                        let f = if *b == Builtin::RendszerFut { "fut" } else { "leallit" };
                        let r = self.emit_tmp(&format!("call i64 @aur_rendszer_{}(i64 {})", f, vals[0]));
                        return self.emit_tmp(&format!("icmp ne i64 {}, 0", r));
                    }
                    Builtin::FajlLetezik => {
                        let r = self.emit_tmp(&format!("call i64 @aur_fajl_letezik(ptr {})", vals[0]));
                        return self.emit_tmp(&format!("icmp ne i64 {}, 0", r));
                    }
                };
                self.emit_tmp(&call)
            }
        }
    }

    fn result_is_ok(&mut self, r: &str) -> String {
        let addr = self.emit_tmp(&format!("getelementptr inbounds i8, ptr {}, i64 {}", r, HEADER));
        let ok = self.emit_tmp(&format!("load i64, ptr {}", addr));
        self.emit_tmp(&format!("icmp ne i64 {}, 0", ok))
    }

    /// A sikeres T! érték tartalma saját referenciaként; a T! objektumot elengedi.
    fn result_take_value(&mut self, r: &str, ty: &Ty) -> String {
        if *ty == Ty::Void {
            self.release(r);
            return String::new();
        }
        let addr = self.emit_tmp(&format!("getelementptr inbounds i8, ptr {}, i64 {}", r, HEADER + 8));
        let v = self.load_slot(&addr, ty);
        if ty.is_ref() {
            self.retain(&v);
        }
        self.release(r);
        v
    }

    /// `kif else e => kezelo`
    fn else_expr(&mut self, value: &TExpr, err_local: Option<LocalId>, handler: &ElseHandler, ty: &Ty) -> String {
        let r = self.expr(value);
        let slot = (*ty != Ty::Void).then(|| {
            let slot = self.tmp();
            let _ = writeln!(self.extra_allocas, "  {} = alloca {}", slot, llvm_type(ty));
            slot
        });
        let ok = self.result_is_ok(&r);
        let ok_l = self.label("else.ok");
        let err_l = self.label("else.err");
        let end_l = self.label("else.end");
        self.terminate(&format!("br i1 {}, label %{}, label %{}", ok, ok_l, err_l));

        self.start_block(&ok_l);
        let v = self.result_take_value(&r, ty);
        if let Some(slot) = &slot {
            self.emit(&format!("store {} {}, ptr {}", llvm_type(ty), v, slot));
        }
        self.terminate(&format!("br label %{}", end_l));

        self.start_block(&err_l);
        if let Some(id) = err_local {
            let addr = self.emit_tmp(&format!("getelementptr inbounds i8, ptr {}, i64 {}", r, HEADER + 16));
            let msg = self.emit_tmp(&format!("load ptr, ptr {}", addr));
            self.retain(&msg);
            let local = self.slots[id].clone();
            let old = self.emit_tmp(&format!("load ptr, ptr {}", local));
            self.emit(&format!("store ptr {}, ptr {}", msg, local));
            self.release(&old);
        }
        self.release(&r);
        match handler {
            ElseHandler::Expr(h) => {
                let hv = self.expr(h);
                match &slot {
                    Some(slot) => self.emit(&format!("store {} {}, ptr {}", llvm_type(ty), hv, slot)),
                    None if h.ty.is_ref() => self.release(&hv),
                    None => {}
                }
            }
            ElseHandler::Block(stmts, value) => {
                self.block(stmts);
                if let (Some(v), Some(slot)) = (value, &slot) {
                    let hv = self.expr(v);
                    self.emit(&format!("store {} {}, ptr {}", llvm_type(ty), hv, slot));
                }
            }
        }
        if !self.terminated {
            self.terminate(&format!("br label %{}", end_l));
        }

        self.start_block(&end_l);
        match &slot {
            Some(slot) => self.emit_tmp(&format!("load {}, ptr {}", llvm_type(ty), slot)),
            None => String::new(),
        }
    }

    /// Csak olvasó futtatókörnyezeti függvény hívása (`aur_<func>`). Az objektum argumentumokat
    /// kölcsönadja; a bool i64-ként megy át és jön vissza.
    fn rt_call(&mut self, func: &str, args: &[TExpr], bits: u32, ret: &Ty) -> String {
        let mut list = Vec::new();
        let mut decl = Vec::new();
        let mut temps = Vec::new();
        for (i, a) in args.iter().enumerate() {
            let (v, owned) = self.expr_borrowed(a);
            temps.push((v.clone(), owned));
            if bits & (1 << i) != 0 {
                let b = self.to_bits(&v, &a.ty);
                list.push(format!("i64 {}", b));
                decl.push("i64");
            } else if a.ty == Ty::Bool {
                let w = self.emit_tmp(&format!("zext i1 {} to i64", v));
                list.push(format!("i64 {}", w));
                decl.push("i64");
            } else {
                list.push(format!("{} {}", llvm_type(&a.ty), v));
                decl.push(llvm_type(&a.ty));
            }
        }
        let ret_bits = bits & RET_BITS != 0;
        let ret_ll = if *ret == Ty::Bool || ret_bits { "i64" } else { llvm_type(ret) };
        self.rt_decls
            .entry(func.to_string())
            .or_insert_with(|| format!("declare {} @aur_{}({})", ret_ll, func, decl.join(", ")));
        let call = format!("call {} @aur_{}({})", ret_ll, func, list.join(", "));
        let result = if *ret == Ty::Void {
            self.emit(&call);
            String::new()
        } else if ret_bits {
            let r = self.emit_tmp(&call);
            self.from_bits(&r, ret)
        } else if *ret == Ty::Bool {
            let r = self.emit_tmp(&call);
            self.emit_tmp(&format!("icmp ne i64 {}, 0", r))
        } else {
            self.emit_tmp(&call)
        };
        // a futtatókörnyezet a szótár oszlopából rekordmutatók listáját készíti: lapos rekordnál
        // inline listává alakítjuk (a többi listát visszaadó RtCall a bemenet típusát őrzi)
        let result = match ret {
            Ty::List(e) if (func == "map_values" || func == "map_keys") && lapos_elem(self.program, e) => {
                let desc = list_type_desc(self.program, e);
                self.emit_tmp(&format!("call ptr @aur_lista_laposit(ptr {}, ptr {})", result, desc))
            }
            _ => result,
        };
        for (v, owned) in temps {
            self.drop_temp(&v, owned);
        }
        result
    }

    /// Closure hívása: a függvénymutató a fejléc után áll, első argumentuma maga a closure.
    fn call_closure(&mut self, closure: &str, args: &[String], ret: &Ty) -> String {
        let fp_addr = self.emit_tmp(&format!("getelementptr inbounds i8, ptr {}, i64 {}", closure, HEADER));
        let fp = self.emit_tmp(&format!("load ptr, ptr {}", fp_addr));
        let call = format!("call {} {}({})", llvm_type(ret), fp, args.join(", "));
        if *ret == Ty::Void {
            self.emit(&call);
            String::new()
        } else {
            self.emit_tmp(&call)
        }
    }

    /// `par_map` / `par_filter` / `par_reduce`: a futtatókörnyezet a listát szeletekre bontja, és a
    /// szeleteket több szálon a hívási helyhez generált ciklusfüggvénnyel dolgozza fel
    /// (`par_ciklus`). A lista és a függvényérték kölcsönzött: a hívás végéig élnek.
    fn par_op(&mut self, op: ListOp, list: &TExpr, func: &TExpr, init: Option<&TExpr>, result_ty: &Ty) -> String {
        let Ty::List(elem) = &list.ty else { unreachable!() };
        let elem = elem.as_ref().clone();
        let index = self.par_db;
        self.par_db += 1;
        // lambdánál közvetlen hívás (a törzse a ciklusba olvasztható), különben a closure mutatója
        let kozvetlen = match &func.kind {
            TExprKind::Closure { func, .. } => Some(symbol(func)),
            _ => None,
        };
        let init_v = init.map(|i| (self.expr(i), i.ty.clone()));
        let (l, l_owned) = self.expr_borrowed(list);
        let (f, f_owned) = self.expr_borrowed(func);
        let result = match op {
            ListOp::ParMap => {
                let Ty::List(out) = result_ty else { unreachable!() };
                self.thunks.push(par_ciklus(index, op, &elem, out, kozvetlen.as_deref()));
                let desc = list_type_desc(self.program, out);
                self.emit_tmp(&format!("call ptr @aur_par_map(ptr {l}, ptr {f}, ptr @\"aur.par.{index}\", ptr {desc})"))
            }
            ListOp::ParFilter => {
                self.thunks.push(par_ciklus(index, op, &elem, &Ty::Bool, kozvetlen.as_deref()));
                self.emit_tmp(&format!("call ptr @aur_par_filter(ptr {l}, ptr {f}, ptr @\"aur.par.{index}\")"))
            }
            ListOp::ParReduce => {
                self.thunks.push(par_ciklus(index, op, &elem, &elem, kozvetlen.as_deref()));
                let (v, ty) = init_v.unwrap();
                let bits = self.to_bits(&v, &ty);
                let r = self.emit_tmp(&format!(
                    "call i64 @aur_par_reduce(ptr {l}, ptr {f}, ptr @\"aur.par.{index}\", ptr @\"aur.par.comb.{index}\", i64 {bits})"
                ));
                self.from_bits(&r, &elem)
            }
            _ => unreachable!(),
        };
        self.drop_temp(&l, l_owned);
        self.drop_temp(&f, f_owned);
        result
    }

    /// `each` / `map` / `filter` / `reduce`: ciklus a lista elemein, a függvényérték hívásával.
    fn list_op(&mut self, op: ListOp, list: &TExpr, func: &TExpr, init: Option<&TExpr>, result_ty: &Ty) -> String {
        let Ty::List(elem) = &list.ty else { unreachable!() };
        let Ty::Fn(_, fn_ret) = &func.ty else { unreachable!() };
        let elem = elem.as_ref().clone();
        let fn_ret = fn_ret.as_ref().clone();

        let acc_slot = init.map(|init| {
            let v = self.expr(init);
            let slot = self.tmp(); // egyedi név a veremhelynek
            let _ = writeln!(self.extra_allocas, "  {} = alloca {}", slot, llvm_type(&init.ty));
            self.emit(&format!("store {} {}, ptr {}", llvm_type(&init.ty), v, slot));
            slot
        });
        let (l, l_owned) = self.expr_borrowed(list);
        let (f, f_owned) = self.expr_borrowed(func);
        let result = match op {
            ListOp::Map | ListOp::Filter => {
                let Ty::List(out_elem) = result_ty else { unreachable!() };
                let desc = list_type_desc(self.program, out_elem);
                Some(self.emit_tmp(&format!("call ptr @aur_list_new(ptr {}, i64 0)", desc)))
            }
            _ => None,
        };
        let len_addr = self.emit_tmp(&format!("getelementptr inbounds i8, ptr {}, i64 {}", l, HEADER));
        let len = self.emit_tmp(&format!("load i64, ptr {}", len_addr));

        let idx_slot = self.tmp();
        let _ = writeln!(self.extra_allocas, "  {} = alloca i64", idx_slot);
        self.emit(&format!("store i64 0, ptr {}", idx_slot));
        let cond_l = self.label("loop.cond");
        let body_l = self.label("loop.body");
        let end_l = self.label("loop.end");
        self.terminate(&format!("br label %{}", cond_l));
        self.start_block(&cond_l);
        let i = self.emit_tmp(&format!("load i64, ptr {}", idx_slot));
        let more = self.emit_tmp(&format!("icmp slt i64 {}, {}", i, len));
        self.terminate(&format!("br i1 {}, label %{}, label %{}", more, body_l, end_l));
        self.start_block(&body_l);

        // az elem saját referenciaként kerül a hívott függvényhez
        let inline_elem = lapos_elem(self.program, &elem);
        let x = if elem == Ty::Bool {
            let addr = self.emit_tmp(&format!("call ptr @aur_list_at_b(ptr {}, i64 {}, i64 0)", l, i));
            self.load_bajt(&addr)
        } else if inline_elem {
            // lapos rekord lista: a hívott saját másolatot kap (lent nincs külön retain)
            self.emit_tmp(&format!("call ptr @aur_lista_kimasol(ptr {}, i64 {}, i64 0)", l, i))
        } else {
            let addr = self.emit_tmp(&format!("call ptr @aur_list_at(ptr {}, i64 {}, i64 0)", l, i));
            self.load_slot(&addr, &elem)
        };
        if elem.is_ref() && !inline_elem {
            self.retain(&x);
        }
        let x_arg = format!("{} {}", llvm_type(&elem), x);
        match op {
            ListOp::Each => {
                let r = self.call_closure(&f, &[format!("ptr {}", f), x_arg], &fn_ret);
                if fn_ret.is_ref() {
                    self.release(&r);
                }
            }
            ListOp::Map => {
                let r = self.call_closure(&f, &[format!("ptr {}", f), x_arg], &fn_ret);
                let bits = self.to_bits(&r, &fn_ret);
                self.emit(&format!("call void @aur_list_push(ptr {}, i64 {})", result.as_ref().unwrap(), bits));
            }
            ListOp::Filter => {
                if elem.is_ref() {
                    self.retain(&x); // egy a hívásnak, egy az esetleges megtartásnak
                }
                let keep = self.call_closure(&f, &[format!("ptr {}", f), x_arg], &Ty::Bool);
                let keep_l = self.label("filter.keep");
                let skip_l = self.label("filter.skip");
                let next_l = self.label("filter.next");
                self.terminate(&format!("br i1 {}, label %{}, label %{}", keep, keep_l, skip_l));
                self.start_block(&keep_l);
                let bits = self.to_bits(&x, &elem);
                self.emit(&format!("call void @aur_list_push(ptr {}, i64 {})", result.as_ref().unwrap(), bits));
                self.terminate(&format!("br label %{}", next_l));
                self.start_block(&skip_l);
                if elem.is_ref() {
                    self.release(&x);
                }
                self.terminate(&format!("br label %{}", next_l));
                self.start_block(&next_l);
            }
            ListOp::Reduce => {
                let slot = acc_slot.as_ref().unwrap();
                let acc_ty = llvm_type(result_ty);
                let a = self.emit_tmp(&format!("load {}, ptr {}", acc_ty, slot));
                let r = self.call_closure(&f, &[format!("ptr {}", f), format!("{} {}", acc_ty, a), x_arg], result_ty);
                self.emit(&format!("store {} {}, ptr {}", acc_ty, r, slot));
            }
            ListOp::ParMap | ListOp::ParFilter | ListOp::ParReduce => unreachable!("a par_op kezeli"),
        }
        let next = self.emit_tmp(&format!("add i64 {}, 1", i));
        self.emit(&format!("store i64 {}, ptr {}", next, idx_slot));
        self.terminate(&format!("br label %{}", cond_l));
        self.start_block(&end_l);

        self.drop_temp(&l, l_owned);
        self.drop_temp(&f, f_owned);
        match op {
            ListOp::Each => String::new(),
            ListOp::Map | ListOp::Filter => result.unwrap(),
            ListOp::Reduce => {
                let slot = acc_slot.unwrap();
                self.emit_tmp(&format!("load {}, ptr {}", llvm_type(result_ty), slot))
            }
            ListOp::ParMap | ListOp::ParFilter | ListOp::ParReduce => unreachable!("a par_op kezeli"),
        }
    }

    /// `string(x)` – a futtatókörnyezet formázza.
    fn to_string(&mut self, inner: &TExpr) -> String {
        match &inner.ty {
            Ty::Fixed(f) if !f.signed && f.bits == 64 => {
                let v = self.expr(inner);
                self.emit_tmp(&format!("call ptr @aur_str_from_u64(i64 {})", v))
            }
            Ty::F32 => {
                let v = self.expr(inner);
                self.emit_tmp(&format!("call ptr @aur_str_from_f32(double {})", v))
            }
            Ty::Mutato => {
                let v = self.expr(inner);
                self.emit_tmp(&format!("call ptr @aur_str_from_mutato(ptr {})", v))
            }
            Ty::Int | Ty::Fixed(_) => {
                let v = self.expr(inner);
                self.emit_tmp(&format!("call ptr @aur_str_from_int(i64 {})", v))
            }
            Ty::Float => {
                let v = self.expr(inner);
                self.emit_tmp(&format!("call ptr @aur_str_from_float(double {})", v))
            }
            Ty::Bool => {
                let v = self.expr(inner);
                let w = self.emit_tmp(&format!("zext i1 {} to i64", v));
                self.emit_tmp(&format!("call ptr @aur_str_from_bool(i64 {})", w))
            }
            _ => {
                let (v, owned) = self.expr_borrowed(inner);
                let s = self.emit_tmp(&format!("call ptr @aur_str_from_obj(ptr {})", v));
                self.drop_temp(&v, owned);
                s
            }
        }
    }

    /// C-függvény hívása a C ABI szerint: a kis egészek csonkítva (előjel- / nullkiterjesztés
    /// attribútummal), az f32 float-ként, a string a NUL-lal zárt adatára, a bajtok az adatára
    /// mutató pointerként (a hívás idejére kölcsönadva).
    fn kulso_hivas(&mut self, nev: &str, args: &[TExpr], ret: &Ty) -> String {
        let c_tipus = |t: &Ty, eredmeny: bool| -> String {
            match t {
                Ty::Fixed(f) if f.bits < 32 => {
                    let attr = if f.signed { "signext" } else { "zeroext" };
                    if eredmeny { format!("{} {}", attr, f.ll()) } else { format!("{} {}", f.ll(), attr) }
                }
                Ty::Fixed(f) => f.ll(),
                Ty::Int => "i64".into(),
                Ty::F32 => "float".into(),
                Ty::Float => "double".into(),
                Ty::Bool => if eredmeny { "zeroext i1".into() } else { "i1 zeroext".into() },
                Ty::Void => "void".into(),
                _ => "ptr".into(),
            }
        };
        let mut lista = Vec::new();
        let mut decl = Vec::new();
        let mut ideiglenes = Vec::new();
        for a in args {
            let (v, owned) = self.expr_borrowed(a);
            ideiglenes.push((v.clone(), owned));
            let ct = c_tipus(&a.ty, false);
            let ertek = match &a.ty {
                Ty::Fixed(f) if f.bits < 64 => self.emit_tmp(&format!("trunc i64 {} to {}", v, f.ll())),
                Ty::F32 => self.emit_tmp(&format!("fptrunc double {} to float", v)),
                // aur_str: fejléc, hossz, majd az adat (NUL-lal zárva)
                Ty::Str => self.emit_tmp(&format!("getelementptr inbounds i8, ptr {}, i64 {}", v, HEADER + 8)),
                // aur_bajtok: fejléc, hossz, kapacitás, adatmutató
                Ty::Bajtok => {
                    let hely = self.emit_tmp(&format!("getelementptr inbounds i8, ptr {}, i64 {}", v, HEADER + 16));
                    self.emit_tmp(&format!("load ptr, ptr {}", hely))
                }
                _ => v.clone(),
            };
            lista.push(format!("{} {}", ct, ertek));
            decl.push(ct);
        }
        let ret_c = c_tipus(ret, true);
        self.rt_decls
            .entry(format!("kulso:{}", nev))
            .or_insert_with(|| format!("declare {} @{}({})", ret_c, nev, decl.join(", ")));
        let hivas = format!("call {} @{}({})", ret_c, nev, lista.join(", "));
        let eredmeny = if *ret == Ty::Void {
            self.emit(&hivas);
            String::new()
        } else {
            let r = self.emit_tmp(&hivas);
            match ret {
                Ty::Fixed(f) if f.bits < 64 => {
                    let ext = if f.signed { "sext" } else { "zext" };
                    self.emit_tmp(&format!("{} {} {} to i64", ext, f.ll(), r))
                }
                Ty::F32 => self.emit_tmp(&format!("fpext float {} to double", r)),
                _ => r,
            }
        };
        for (v, owned) in ideiglenes {
            self.drop_temp(&v, owned);
        }
        eredmeny
    }

    /// Hibaág: ha `feltetel` igaz, a `hivas` (egy noreturn futtatókörnyezeti hívás) fut.
    fn hibaag(&mut self, feltetel: &str, hivas: &str) {
        let fail_l = self.label("fix.hiba");
        let ok_l = self.label("fix.ok");
        self.terminate(&format!("br i1 {}, label %{}, label %{}", feltetel, fail_l, ok_l));
        self.start_block(&fail_l);
        self.emit(hivas);
        self.terminate("unreachable");
        self.start_block(&ok_l);
    }

    /// iN érték kiterjesztése a tárolt 64 bites alakra (előjeles: sext, előjel nélküli: zext).
    fn fix_kiterjeszt(&mut self, f: FixInt, v: &str) -> String {
        if f.bits == 64 {
            return v.to_string();
        }
        let op = if f.signed { "sext" } else { "zext" };
        self.emit_tmp(&format!("{} {} {} to i64", op, f.ll(), v))
    }

    fn fix_szukit(&mut self, f: FixInt, v: &str) -> String {
        if f.bits == 64 {
            return v.to_string();
        }
        self.emit_tmp(&format!("trunc i64 {} to {}", v, f.ll()))
    }

    /// Fix szélességű egészek művelete: a túlcsordulás (+ - * /) futásidejű hiba, a +% -% *%
    /// körbefordul; az összehasonlítás az előjel szerint.
    fn fix_binary(&mut self, op: BinOp, f: FixInt, l: &str, r: &str, line: usize) -> String {
        let pred = |op: BinOp| -> &'static str {
            match (op, f.signed) {
                (BinOp::Eq, _) => "eq",
                (BinOp::Ne, _) => "ne",
                (BinOp::Lt, true) => "slt",
                (BinOp::Le, true) => "sle",
                (BinOp::Gt, true) => "sgt",
                (BinOp::Ge, true) => "sge",
                (BinOp::Lt, false) => "ult",
                (BinOp::Le, false) => "ule",
                (BinOp::Gt, false) => "ugt",
                (BinOp::Ge, false) => "uge",
                (other, _) => unreachable!("nem összehasonlítás: {:?}", other),
            }
        };
        if matches!(op, BinOp::Eq | BinOp::Ne | BinOp::Lt | BinOp::Le | BinOp::Gt | BinOp::Ge) {
            // a tárolt alak normalizált, így a 64 bites összehasonlítás helyes
            return self.emit_tmp(&format!("icmp {} i64 {}, {}", pred(op), l, r));
        }
        let t = f.ll();
        let a = self.fix_szukit(f, l);
        let b = self.fix_szukit(f, r);
        let tulcsordulas = format!("call void @aur_tulcsordulas(i64 {}, i64 {})", line, f.kod());
        let eredmeny = match op {
            BinOp::Add | BinOp::Sub | BinOp::Mul => {
                let muvelet = match op {
                    BinOp::Add => "add",
                    BinOp::Sub => "sub",
                    _ => "mul",
                };
                let intr = format!("llvm.{}{}.with.overflow.{}", if f.signed { "s" } else { "u" }, muvelet, t);
                self.rt_decls
                    .entry(intr.clone())
                    .or_insert_with(|| format!("declare {{{t}, i1}} @{intr}({t}, {t})"));
                let par = self.emit_tmp(&format!("call {{{t}, i1}} @{intr}({t} {a}, {t} {b})"));
                let v = self.emit_tmp(&format!("extractvalue {{{t}, i1}} {par}, 0"));
                let o = self.emit_tmp(&format!("extractvalue {{{t}, i1}} {par}, 1"));
                self.hibaag(&o, &tulcsordulas);
                v
            }
            BinOp::WrapAdd => self.emit_tmp(&format!("add {t} {a}, {b}")),
            BinOp::WrapSub => self.emit_tmp(&format!("sub {t} {a}, {b}")),
            BinOp::WrapMul => self.emit_tmp(&format!("mul {t} {a}, {b}")),
            BinOp::Div | BinOp::Mod => {
                let nulla = self.emit_tmp(&format!("icmp eq {t} {b}, 0"));
                self.hibaag(&nulla, &format!("call void @aur_div_fail(i64 0, i64 {})", line));
                let mut oszto = b.clone();
                if f.signed {
                    // MIN / -1 túlcsordul; MIN % -1 = 0 (az LLVM-ben nem definiált, ezért kikerüljük)
                    let min = -(1i128 << (f.bits - 1));
                    let m1 = self.emit_tmp(&format!("icmp eq {t} {b}, -1"));
                    let am = self.emit_tmp(&format!("icmp eq {t} {a}, {min}"));
                    let rossz = self.emit_tmp(&format!("and i1 {m1}, {am}"));
                    if op == BinOp::Div {
                        self.hibaag(&rossz, &tulcsordulas);
                    } else {
                        oszto = self.emit_tmp(&format!("select i1 {rossz}, {t} 1, {t} {b}"));
                    }
                }
                let instr = match (op, f.signed) {
                    (BinOp::Div, true) => "sdiv",
                    (BinOp::Div, false) => "udiv",
                    (_, true) => "srem",
                    (_, false) => "urem",
                };
                self.emit_tmp(&format!("{instr} {t} {a}, {oszto}"))
            }
            other => unreachable!("{:?} fix típuson", other),
        };
        self.fix_kiterjeszt(f, &eredmeny)
    }

    /// double → f32 pontosság (kerekítés), vissza double-ként.
    fn f32_kerekit(&mut self, v: &str) -> String {
        let f = self.emit_tmp(&format!("fptrunc double {} to float", v));
        self.emit_tmp(&format!("fpext float {} to double", f))
    }

    fn f32_binary(&mut self, op: BinOp, l: &str, r: &str) -> String {
        let r_ = self.binary(op, &Ty::Float, l, r);
        if matches!(op, BinOp::Add | BinOp::Sub | BinOp::Mul | BinOp::Div | BinOp::Mod) {
            self.f32_kerekit(&r_)
        } else {
            r_
        }
    }

    /// Átváltás számtípusok között, a céltípus tartományának ellenőrzésével.
    fn atvalt(&mut self, v: &str, honnan: &Ty, hova: &Ty, line: usize) -> String {
        let egesz = |t: &Ty| matches!(t, Ty::Int | Ty::Fixed(_));
        let u64_ = |t: &Ty| matches!(t, Ty::Fixed(f) if !f.signed && f.bits == 64);
        let elojeles = |t: &Ty| matches!(t, Ty::Int) || matches!(t, Ty::Fixed(f) if f.signed);
        let cel_kod = match hova {
            Ty::Fixed(f) => f.kod(),
            _ => 0,
        };
        match (honnan, hova) {
            (h, c) if egesz(h) && egesz(c) => {
                let hivas = format!(
                    "call void @aur_atvaltas_hiba(i64 {}, i64 {}, i64 {}, i64 {})",
                    line, v, u64_(h) as i64, cel_kod
                );
                match c {
                    Ty::Int => {
                        if u64_(h) {
                            let rossz = self.emit_tmp(&format!("icmp slt i64 {}, 0", v));
                            self.hibaag(&rossz, &hivas);
                        }
                    }
                    Ty::Fixed(f) if f.bits == 64 => {
                        // u64: a forrás negatív értéke nem fér el
                        if elojeles(h) {
                            let rossz = self.emit_tmp(&format!("icmp slt i64 {}, 0", v));
                            self.hibaag(&rossz, &hivas);
                        }
                    }
                    Ty::Fixed(f) => {
                        let (min, max) = (f.min() as i64, f.max() as i64);
                        let rossz = if u64_(h) {
                            self.emit_tmp(&format!("icmp ugt i64 {}, {}", v, max))
                        } else {
                            let kicsi = self.emit_tmp(&format!("icmp slt i64 {}, {}", v, min));
                            let nagy = self.emit_tmp(&format!("icmp sgt i64 {}, {}", v, max));
                            self.emit_tmp(&format!("or i1 {}, {}", kicsi, nagy))
                        };
                        self.hibaag(&rossz, &hivas);
                    }
                    _ => unreachable!(),
                }
                v.to_string()
            }
            (h, c) if !egesz(h) && egesz(c) => {
                // lebegőpontosból egészbe: nulla felé csonkít; NaN és tartományon kívül: hiba
                let (also, felso) = match c {
                    Ty::Int => (-9223372036854775808.0f64, 9223372036854775808.0f64),
                    Ty::Fixed(f) => ((f.min() - 1) as f64, (f.max() + 1) as f64),
                    _ => unreachable!(),
                };
                let also_op = if matches!(c, Ty::Int) { "oge" } else { "ogt" };
                let a = self.emit_tmp(&format!("fcmp {} double {}, {}", also_op, v, float_literal(also)));
                let f_ = self.emit_tmp(&format!("fcmp olt double {}, {}", v, float_literal(felso)));
                let jo = self.emit_tmp(&format!("and i1 {}, {}", a, f_));
                let rossz = self.emit_tmp(&format!("xor i1 {}, true", jo));
                self.hibaag(&rossz, &format!("call void @aur_atvaltas_hiba_float(i64 {}, double {}, i64 {})", line, v, cel_kod));
                let instr = if u64_(c) { "fptoui" } else { "fptosi" };
                self.emit_tmp(&format!("{} double {} to i64", instr, v))
            }
            (h, c) if egesz(h) => {
                let instr = if u64_(h) { "uitofp" } else { "sitofp" };
                let d = self.emit_tmp(&format!("{} i64 {} to double", instr, v));
                if *c == Ty::F32 {
                    self.f32_kerekit(&d)
                } else {
                    d
                }
            }
            (_, Ty::F32) => self.f32_kerekit(v),
            _ => v.to_string(), // f32 → float: a tárolt double maga az érték
        }
    }

    /// Egész osztás / maradék előtt: nulla osztó és az `int` legkisebb értékének -1-gyel osztása
    /// futásidejű hiba (a processzor egyébként jelzéssel állítaná le a programot).
    fn int_div_check(&mut self, l: &str, r: &str, line: usize) {
        if matches!(r.parse::<i64>(), Ok(v) if v != 0 && v != -1) {
            return; // ismert, ártalmatlan osztó
        }
        let zero = self.emit_tmp(&format!("icmp eq i64 {}, 0", r));
        let minus = self.emit_tmp(&format!("icmp eq i64 {}, -1", r));
        let min = self.emit_tmp(&format!("icmp eq i64 {}, {}", l, i64::MIN));
        let over = self.emit_tmp(&format!("and i1 {}, {}", minus, min));
        let bad = self.emit_tmp(&format!("or i1 {}, {}", zero, over));
        let fail_l = self.label("div.hiba");
        let ok_l = self.label("div.ok");
        self.terminate(&format!("br i1 {}, label %{}, label %{}", bad, fail_l, ok_l));
        self.start_block(&fail_l);
        self.emit(&format!("call void @aur_div_fail(i64 {}, i64 {})", r, line));
        self.terminate("unreachable");
        self.start_block(&ok_l);
    }

    fn binary(&mut self, op: BinOp, ty: &Ty, l: &str, r: &str) -> String {
        match ty {
            Ty::Int => {
                let instr = match op {
                    BinOp::Add | BinOp::WrapAdd => "add",
                    BinOp::Sub | BinOp::WrapSub => "sub",
                    BinOp::Mul | BinOp::WrapMul => "mul",
                    BinOp::Div => "sdiv",
                    BinOp::Mod => "srem",
                    _ => {
                        let pred = int_predicate(op);
                        return self.emit_tmp(&format!("icmp {} i64 {}, {}", pred, l, r));
                    }
                };
                self.emit_tmp(&format!("{} i64 {}, {}", instr, l, r))
            }
            Ty::Float => {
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
                        return self.emit_tmp(&format!("fcmp {} double {}, {}", pred, l, r));
                    }
                };
                self.emit_tmp(&format!("{} double {}, {}", instr, l, r))
            }
            Ty::Bool => self.emit_tmp(&format!("icmp {} i1 {}, {}", int_predicate(op), l, r)),
            Ty::Mutato => self.emit_tmp(&format!("icmp {} ptr {}, {}", int_predicate(op), l, r)),
            other => unreachable!("nem primitív típus: {:?}", other),
        }
    }

    /// Rövidzáras `and` / `or`: a jobb oldal csak szükség esetén értékelődik ki.
    fn logical(&mut self, op: BinOp, l: &TExpr, r: &TExpr) -> String {
        let lv = self.expr(l);
        let from_l = self.current_label.clone();
        let rhs_l = self.label("logic.rhs");
        let end_l = self.label("logic.end");
        let (short_val, br) = if op == BinOp::And {
            ("false", format!("br i1 {}, label %{}, label %{}", lv, rhs_l, end_l))
        } else {
            ("true", format!("br i1 {}, label %{}, label %{}", lv, end_l, rhs_l))
        };
        self.terminate(&br);
        self.start_block(&rhs_l);
        let rv = self.expr(r);
        let from_r = self.current_label.clone();
        self.terminate(&format!("br label %{}", end_l));
        self.start_block(&end_l);
        self.emit_tmp(&format!("phi i1 [ {}, %{} ], [ {}, %{} ]", short_val, from_l, rv, from_r))
    }
}

/// Az `async fn` feladattörzse: a feladat argumentumhelyeiről átveszi az argumentumokat,
/// meghívja a függvényt, és az eredményt 64 bites mintaként adja vissza a futtatókörnyezetnek.
fn task_body(f: &TFunction) -> String {
    let mut body = String::new();
    let mut args = Vec::new();
    for (i, &id) in f.params.iter().enumerate() {
        let ty = &f.locals[id].ty;
        let _ = writeln!(body, "  %s{i} = call ptr @aur_task_arg(ptr %task, i64 {i})");
        let _ = writeln!(body, "  %b{i} = load i64, ptr %s{i}");
        let conv = match ty {
            Ty::Int | Ty::Fixed(_) => None,
            Ty::Float | Ty::F32 => Some(format!("bitcast i64 %b{i} to double")),
            Ty::Bool => Some(format!("trunc i64 %b{i} to i1")),
            _ => Some(format!("inttoptr i64 %b{i} to ptr")),
        };
        let v = match conv {
            Some(c) => {
                let _ = writeln!(body, "  %a{i} = {c}");
                format!("%a{i}")
            }
            None => format!("%b{i}"),
        };
        args.push(format!("{} {}", llvm_type(ty), v));
    }
    let call = format!("call {} {}({})", llvm_type(&f.ret), symbol(&f.symbol), args.join(", "));
    let result = match &f.ret {
        Ty::Void => {
            let _ = writeln!(body, "  {call}");
            "0".to_string()
        }
        Ty::Int | Ty::Fixed(_) => {
            let _ = writeln!(body, "  %r = {call}");
            "%r".to_string()
        }
        other => {
            let _ = writeln!(body, "  %r = {call}");
            let conv = match other {
                Ty::Float | Ty::F32 => "bitcast double %r to i64",
                Ty::Bool => "zext i1 %r to i64",
                _ => "ptrtoint ptr %r to i64",
            };
            let _ = writeln!(body, "  %rb = {conv}");
            "%rb".to_string()
        }
    };
    format!(
        "define internal i64 @\"aur.taskbody.{}\"(ptr %task) {{\nentry:\n{}  ret i64 {}\n}}\n",
        escape_name(&f.symbol),
        body,
        result
    )
}

/// COW-egyediség előrehozása (3.6): azok a helyi változók, amelyeknek az objektumát az utasítások
/// csak *belülről* írják (`xs[i] = …`, `p.x = …`, `xs.push(…)`), értékként pedig sehol nem adják
/// tovább – csak kölcsönzik (`xs[i]`, `p.x`, `len(xs)`) vagy `return x`-szel visszaadják –, és
/// egészében sem írják felül. Ezekre az írás előtti `aur_unique` egyszer is elég: a ciklus előtt
/// (ciklusnál) vagy a függvény elején (paraméternél), nem minden írásnál. Ha az objektum közben
/// megosztottá válhatna, az csak egy értékként átadott előfordulással lehetne – az kizárja.
#[derive(Default)]
struct Gyujto {
    /// belülről írt helyi objektumok
    irt: std::collections::HashSet<usize>,
    /// egészében felülírt helyi változók
    kizart: std::collections::HashSet<usize>,
    /// a helyi változó összes előfordulása, és ebből a kölcsönzött / mozgatott
    osszes: std::collections::HashMap<usize, usize>,
    kolcson: std::collections::HashMap<usize, usize>,
    blokkok: Vec<Vec<TStmt>>,
    /// a `return` utasítások értéke: a visszaadott helyi változó, vagy None (más kifejezés / üres)
    visszaadott: Vec<Option<usize>>,
}

fn gyujt(stmts: &[TStmt], felt: Option<&TExpr>) -> Gyujto {
    fn hely(g: &mut Gyujto, p: &TPlace) {
        if let Root::Local(id) = p.root {
            if p.path.is_empty() {
                g.kizart.insert(id);
            } else {
                g.irt.insert(id);
            }
        }
    }
    fn kif(g: &mut Gyujto, e: &TExpr) {
        match &e.kind {
            TExprKind::Local(id) => *g.osszes.entry(*id).or_default() += 1,
            TExprKind::Field(b, _) | TExprKind::Index(b, _, _) | TExprKind::Len(b) => {
                if let TExprKind::Local(id) = b.kind {
                    *g.kolcson.entry(id).or_default() += 1;
                }
            }
            // a lista helyben módosítása: írás (a hely gyökere egészében nem cserélődik)
            TExprKind::Push(p, _) | TExprKind::Pop(p, _) | TExprKind::ListMut { place: p, .. } => {
                if let Root::Local(id) = p.root {
                    g.irt.insert(id);
                }
            }
            // a hibakezelő a hibát helyi változóba írja (egészében), a blokkja utasításainak
            // helyeit külön nézzük (a kifejezéseit a bejárás már látja)
            TExprKind::Else { err_local, handler, .. } => {
                if let Some(id) = err_local {
                    g.kizart.insert(*id);
                }
                if let ElseHandler::Block(b, _) = handler {
                    g.blokkok.push(b.clone());
                }
            }
            _ => {}
        }
    }
    fn utasitasok(g: &mut Gyujto, stmts: &[TStmt]) {
        for s in stmts {
            match s {
                TStmt::Store(p, _) => hely(g, p),
                // `return x`: mozgatás, nem megosztás
                TStmt::Return(Some(e)) => {
                    if let TExprKind::Local(id) = e.kind {
                        *g.kolcson.entry(id).or_default() += 1;
                        g.visszaadott.push(Some(id));
                    } else {
                        g.visszaadott.push(None);
                    }
                }
                TStmt::Return(None) => g.visszaadott.push(None),
                TStmt::If { branches, else_body } => {
                    for (_, b) in branches {
                        utasitasok(g, b);
                    }
                    utasitasok(g, else_body);
                }
                TStmt::While { body, .. } => utasitasok(g, body),
                TStmt::Atiranyit { body, .. } => utasitasok(g, std::slice::from_ref(body.as_ref())),
                _ => {}
            }
        }
    }
    let mut g = Gyujto::default();
    {
        let mut cb = |e: &TExpr| kif(&mut g, e);
        for s in stmts {
            crate::gpu::visit_stmt(s, &mut cb);
        }
        if let Some(c) = felt {
            crate::gpu::visit_stmt(&TStmt::Expr(c.clone()), &mut cb);
        }
    }
    utasitasok(&mut g, stmts);
    while let Some(b) = g.blokkok.pop() {
        utasitasok(&mut g, &b);
    }
    g
}

fn egyedi_jeloltek(stmts: &[TStmt], felt: Option<&TExpr>) -> Vec<usize> {
    let g = gyujt(stmts, felt);
    let mut ki: Vec<usize> = g
        .irt
        .iter()
        .copied()
        .filter(|id| !g.kizart.contains(id))
        .filter(|id| g.osszes.get(id).copied().unwrap_or(0) <= g.kolcson.get(id).copied().unwrap_or(0))
        .collect();
    ki.sort();
    ki
}

/// Áthelyezhető-e a tárolás (`x = f(x)`, `xs[i] = f(xs[i])`): a hívás melyik argumentuma
/// viszi el a hely értékét. Csak helyi változón és egyszerű (változó / literál) indexen, és csak
/// ha a változó az argumentumokban máshol nem fordul elő (a hívott így nem érheti el kerülőúton).
fn athelyezheto(place: &TPlace, value: &TExpr) -> Option<usize> {
    let TExprKind::Call { args, .. } = &value.kind else { return None };
    let Root::Local(gyoker) = place.root else { return None };
    if !value.ty.is_ref() {
        return None;
    }
    let egyezik = |a: &TExpr| -> bool {
        match (place.path.as_slice(), &a.kind) {
            ([], TExprKind::Local(id)) => *id == gyoker,
            ([Access::Index(ix, _)], TExprKind::Index(lista, index, _)) => {
                matches!(lista.kind, TExprKind::Local(id) if id == gyoker)
                    && matches!(ix.kind, TExprKind::Int(_) | TExprKind::Local(_))
                    && !matches!(ix.kind, TExprKind::Local(id) if id == gyoker)
                    && **index == *ix
            }
            _ => false,
        }
    };
    let k = args.iter().position(egyezik)?;
    // a gyökérváltozó összes előfordulása az argumentumokban: pontosan egy (a kivett)
    let mut db = 0;
    for a in args {
        crate::gpu::visit_stmt(&TStmt::Expr(a.clone()), &mut |e| {
            if matches!(e.kind, TExprKind::Local(id) if id == gyoker) {
                db += 1;
            }
        });
    }
    (db == 1).then_some(k)
}

/// A modulváltozók zárjának sorszáma: a modulok a modulváltozóik első előfordulásának
/// sorrendjében (ez a függőségi sorrend: az importált modul előbb jön).
fn zar_sorszamok(program: &TProgram) -> Vec<i64> {
    let mut modulok: Vec<&str> = Vec::new();
    program
        .globals
        .iter()
        .map(|g| {
            let m = g.symbol.rsplit_once('.').map(|(m, _)| m).unwrap_or("");
            match modulok.iter().position(|x| *x == m) {
                Some(i) => i as i64,
                None => {
                    modulok.push(m);
                    (modulok.len() - 1) as i64
                }
            }
        })
        .collect()
}

/// A függvénytörzs által olvasott vagy írt modulváltozók.
fn hasznalt_globalisok(s: &TStmt, ki: &mut std::collections::BTreeSet<usize>) {
    let hely = |p: &TPlace, ki: &mut std::collections::BTreeSet<usize>| {
        if let Root::Global(g) = p.root {
            ki.insert(g);
        }
    };
    if let TStmt::Store(p, _) = s {
        hely(p, ki);
    }
    let mut talalt = Vec::new();
    crate::gpu::visit_stmt(s, &mut |e| match &e.kind {
        TExprKind::Global(g) => talalt.push(*g),
        TExprKind::Push(p, _) | TExprKind::Pop(p, _) | TExprKind::ListMut { place: p, .. } => {
            if let Root::Global(g) = p.root {
                talalt.push(g);
            }
        }
        _ => {}
    });
    ki.extend(talalt);
    // a beágyazott utasítások Store-jai (if / while / else-blokk)
    match s {
        TStmt::If { branches, else_body } => {
            for (_, b) in branches {
                b.iter().for_each(|x| hasznalt_globalisok(x, ki));
            }
            else_body.iter().for_each(|x| hasznalt_globalisok(x, ki));
        }
        TStmt::While { body, .. } => body.iter().for_each(|x| hasznalt_globalisok(x, ki)),
        TStmt::Atiranyit { body, .. } => hasznalt_globalisok(body, ki),
        _ => {}
    }
    let mut blokkok = Vec::new();
    crate::gpu::visit_stmt(s, &mut |e| {
        if let TExprKind::Else { handler: ElseHandler::Block(b, _), .. } = &e.kind {
            blokkok.push(b.clone());
        }
    });
    for b in blokkok {
        b.iter().for_each(|x| hasznalt_globalisok(x, ki));
    }
}


/// Elemtípus kódja a futtatókörnyezet számára.
fn kind(t: &Ty) -> i64 {
    match t {
        Ty::Int | Ty::Mutato => 0,
        Ty::Fixed(f) if !f.signed && f.bits == 64 => 5,
        Ty::Fixed(_) => 0,
        Ty::Float => 1,
        Ty::F32 => 4,
        Ty::Bool => 2,
        _ => 3,
    }
}

/// T! érték típusleírója a T fajtája szerint (a futtatókörnyezetben definiált).
fn result_type_desc(inner: &Ty) -> &'static str {
    match inner {
        Ty::Fixed(f) if !f.signed && f.bits == 64 => "@aur_result_u64_type",
        Ty::Void | Ty::Int | Ty::Fixed(_) | Ty::Mutato => "@aur_result_int_type",
        Ty::Float => "@aur_result_float_type",
        Ty::F32 => "@aur_result_f32_type",
        Ty::Bool => "@aur_result_bool_type",
        _ => "@aur_result_obj_type",
    }
}

fn list_type_desc(p: &TProgram, elem: &Ty) -> String {
    match elem {
        Ty::Fixed(f) if !f.signed && f.bits == 64 => "@aur_list_u64_type".into(),
        Ty::Int | Ty::Fixed(_) | Ty::Mutato => "@aur_list_int_type".into(),
        Ty::Float => "@aur_list_float_type".into(),
        Ty::F32 => "@aur_list_f32_type".into(),
        Ty::Bool => "@aur_list_bool_type".into(),
        Ty::Record(id, _) if lapos_rekord(p, *id) => inline_lista_tipus(&p.records[*id].symbol),
        _ => "@aur_list_obj_type".into(),
    }
}

/// A hely lépései előtti típusok: `[gyökér, 1. lépés után, …]` (a `path.len()` darab az elejéről).
fn hely_tipusok(p: &TProgram, place: &TPlace) -> Vec<Ty> {
    let mut ki = vec![place.root_ty.clone()];
    for a in &place.path {
        let akt = ki.last().unwrap().clone();
        let kov = match (a, &akt) {
            (Access::Field(idx), Ty::Record(id, _)) => p.records[*id].fields[*idx].1.clone(),
            (Access::Index(..), Ty::List(e)) => e.as_ref().clone(),
            (Access::MapKey(..), Ty::Map(_, v)) => v.as_ref().clone(),
            _ => Ty::Unknown,
        };
        ki.push(kov);
    }
    ki
}

/// A hely utolsó lépése egy lapos rekord lista eleme-e (`ps[i] = …`): ilyenkor a tárolás másolás.
fn inline_elem_hely(p: &TProgram, place: &TPlace) -> bool {
    let t = hely_tipusok(p, place);
    matches!(place.path.last(), Some(Access::Index(..))) && inline_lista(p, &t[t.len() - 2])
}

/// Lapos rekord (3.6): minden mezője szám vagy bool (nincs benne hivatkozás), nem felsorolt
/// változat és nem packed. Az ilyen rekordok listája érték szerint tárolja őket (K_INLINE).
fn lapos_rekord(p: &TProgram, id: RecordId) -> bool {
    let r = &p.records[id];
    !r.valtozat
        && !r.packed
        && !r.fields.is_empty()
        && r.fields.iter().all(|(_, t)| matches!(t, Ty::Int | Ty::Float | Ty::Bool | Ty::F32 | Ty::Fixed(_)))
}

fn lapos_elem(p: &TProgram, t: &Ty) -> bool {
    matches!(t, Ty::Record(id, _) if lapos_rekord(p, *id))
}

/// A lista elemtípusa lapos rekord-e (az inline tárolású lista).
fn inline_lista(p: &TProgram, lista: &Ty) -> bool {
    matches!(lista, Ty::List(e) if lapos_elem(p, e))
}

/// TBAA (3.6): saját gyökér alatt két típus – a lista fejléce (hossz, adatmutató; csak az
/// `inline_elem_cim` olvasásai) és a lebegőpontos érték (minden `double` mező / elem olvasása és
/// írása a load_slot / store_slot-ban). A kettő sosem ugyanaz a memória, így az LLVM a ciklusban a
/// mezőírások mellett is kiemelheti a lista hosszát és adatát. A címke nélküli (és a futtatókörnyezet
/// más gyökerű) hozzáférései továbbra is bármivel átfedhetnek – ez a biztonságos alapeset.
const TBAA_LISTA_FEJ: &str = "!9000";
const TBAA_DOUBLE: &str = "!9001";
const TBAA_METAADAT: &str = "!8999 = !{!\"aurela tbaa\"}\n!9002 = !{!\"lista-fej\", !8999, i64 0}\n!9000 = !{!9002, !9002, i64 0}\n!9003 = !{!\"double\", !8999, i64 0}\n!9001 = !{!9003, !9003, i64 0}\n";

fn tbaa(ty: &Ty) -> String {
    if llvm_type(ty) == "double" {
        format!(", !tbaa {}", TBAA_DOUBLE)
    } else {
        String::new()
    }
}

/// A helyben módosító klón neve (`Codegen::helyben_modosito`, a k-adik paraméterre).
fn helyben_nev(func: &str, k: usize) -> String {
    format!("@\"aur.{}.helyben{}\"", escape_name(func), k)
}

fn inline_lista_tipus(record_symbol: &str) -> String {
    format!("@\"aur.listatype.{}\"", escape_name(record_symbol))
}

fn type_desc(record_symbol: &str) -> String {
    format!("@\"aur.type.{}\"", escape_name(record_symbol))
}

fn int_predicate(op: BinOp) -> &'static str {
    match op {
        BinOp::Eq => "eq",
        BinOp::Ne => "ne",
        BinOp::Lt => "slt",
        BinOp::Le => "sle",
        BinOp::Gt => "sgt",
        BinOp::Ge => "sge",
        other => unreachable!("nem összehasonlítás: {:?}", other),
    }
}

fn llvm_type(t: &Ty) -> &'static str {
    match t {
        Ty::Int | Ty::Fixed(_) => "i64",
        Ty::Float | Ty::F32 => "double",
        Ty::Bool => "i1",
        Ty::Void => "void",
        Ty::Str | Ty::Atom | Ty::List(_) | Ty::Record(..) | Ty::Fn(..) | Ty::Task(_) | Ty::Fallible(..) | Ty::Map(..) | Ty::Bajtok
        | Ty::Mutato | Ty::Enum(..) | Ty::Tuple(_) | Ty::Csatorna(_) => "ptr",
        Ty::Unknown => unreachable!("kikövetkeztetetlen típus a kódgenerálásban"),
        Ty::BpfKorny(_) | Ty::BpfUt => unreachable!("BPF-környezet natív kódban (a csak BPF-es függvények kimaradnak)"),
        // a gyűrűpuffer modulváltozója natívan csak egy helyőrző (a map a futtatókörnyezetben él)
        Ty::BpfGyuru(..) => "i64",
    }
}

/// A double literált bitpontosan, hexadecimális formában írjuk ki (az LLVM így fogadja el veszteség nélkül).
fn float_literal(v: f64) -> String {
    format!("0x{:016X}", v.to_bits())
}

/// Teljes Aurela név (pl. `matek.gyok`) → LLVM szimbólum.
/// Előtagot kap, hogy ne ütközzön a C könyvtárral és a futtatókörnyezettel.
fn symbol(name: &str) -> String {
    format!("@\"aur.{}\"", escape_name(name))
}

/// Bájtok C-szöveg literálba (`c"..."`) kódolva.
fn encode_bytes(s: &str) -> String {
    let mut enc = String::new();
    for &b in s.as_bytes() {
        if (0x20..0x7f).contains(&b) && b != b'"' && b != b'\\' {
            enc.push(b as char);
        } else {
            let _ = write!(enc, "\\{:02X}", b);
        }
    }
    enc
}

/// Idézőjeles LLVM-névben a `"`, a `\` és a vezérlőkarakterek nem állhatnak nyersen.
fn escape_name(name: &str) -> String {
    // a nem ASCII karakterek UTF-8 formában maradnak, ami idézőjeles névben érvényes
    let mut out = String::new();
    for c in name.chars() {
        if c == '"' || c == '\\' || c.is_control() {
            let mut buf = [0u8; 4];
            for b in c.encode_utf8(&mut buf).bytes() {
                let _ = write!(out, "\\{:02X}", b);
            }
        } else {
            out.push(c);
        }
    }
    out
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::typeck::tests::check_modules;

    fn gen(src: &str) -> String {
        generate(&check_modules(&[("main", src)]).unwrap(), "teszt.aur").cpu
    }

    #[test]
    fn generates_main_and_function() {
        let ir = gen("use io\nfn sq(x: int) -> int\n    return x * x\nfn main()\n    io.print(sq(3))\n");
        assert!(ir.contains("define internal i64 @\"aur.main.sq\"(i64 %\"p.x\")"));
        assert!(ir.contains("define void @aur_user_main()"));
    }

    #[test]
    fn typed_slots_and_ops() {
        let ir = gen("fn main()\n    a := 1.5\n    b := a * 2.0\n    c := b > a and true\n");
        assert!(ir.contains("alloca double"));
        assert!(ir.contains("alloca i1"));
        assert!(ir.contains("fmul double"));
        assert!(ir.contains("fcmp ogt double"));
        assert!(ir.contains("phi i1"));
    }

    #[test]
    fn module_globals() {
        let ir = gen("szam := 5\nnev := \"x\"\nfn main()\n    szam = szam + 1\n");
        assert!(ir.contains("@\"aur.main.szam\" = internal global i64 5"));
        assert!(ir.contains("@\"aur.main.nev\" = internal global ptr @.obj."));
    }

    #[test]
    fn string_literal_is_immortal_object() {
        let ir = gen("use io\nfn main()\n    io.print(\"hé\")\n");
        assert!(ir.contains("{ i64 -1, ptr @aur_string_type, i64 3, [4 x i8] c\"h\\C3\\A9\\00\" }"));
    }

    #[test]
    fn locals_released_on_return() {
        let ir = gen("fn f() -> int\n    xs := [1, 2]\n    return len(xs)\nfn main()\n    f()\n");
        let f = ir.split("define internal i64 @\"aur.main.f\"").nth(1).unwrap();
        let ret = f.find("ret i64").unwrap();
        assert!(f[..ret].contains("call void @aur_release"));
    }

    #[test]
    fn mutation_goes_through_unique() {
        let ir = gen("record P\n    x: int\nfn main()\n    p := P(x: 1)\n    p.x = 2\n");
        assert!(ir.contains("call ptr @aur_unique"));
        assert!(ir.contains("@\"aur.type.main.P\" = private constant"));
    }

    #[test]
    fn float_literal_is_exact() {
        assert_eq!(float_literal(1.0), "0x3FF0000000000000");
    }
}
