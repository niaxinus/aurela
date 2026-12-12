// Kódgenerátor, 1. rész: a program váza, statikus objektumok, függvények, utasítások, helyek.
#include <cstring>
#include <algorithm>
#include "codegen_int.hpp"

// A futtatókörnyezet (C) függvényei és típusleírói.
static const char* RUNTIME_DECLS = R"(@aur_string_type = external constant i8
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
)";

static string join(const vector<string>& v, const string& sep) {
    string r;
    for (size_t i = 0; i < v.size(); i++) { if (i) r += sep; r += v[i]; }
    return r;
}

Generated generate(const TProgram& program, const std::string& source_name) {
    Codegen cg(program);

    // rekordok típusleírói (a futtatókörnyezet ezekből tud felszabadítani, másolni, kiírni)
    string types;
    for (auto& rec : program.records) {
        string name = cg.cstring(rec.name);
        vector<string> names, kinds;
        for (auto& [n, t] : rec.fields) { names.push_back("ptr " + cg.cstring(n)); kinds.push_back("i64 " + to_s(kind(t))); }
        const string& sym = rec.symbol;
        size_t n = rec.fields.size();
        // AUR_RECORD = 1, AUR_ENUM = 8 (a felsorolt típus változata)
        int fajta = rec.valtozat ? 8 : 1;
        types += cat("@\"aur.type.", sym, ".names\" = private constant [", n, " x ptr] [", join(names, ", "), "]\n");
        types += cat("@\"aur.type.", sym, ".kinds\" = private constant [", n, " x i64] [", join(kinds, ", "), "]\n");
        types += cat("@\"aur.type.", sym, "\" = private constant { i64, ptr, i64, ptr, ptr } { i64 ", fajta, ", ptr ", name, ", i64 ", n,
                     ", ptr @\"aur.type.", sym, ".names\", ptr @\"aur.type.", sym, ".kinds\" }\n");
    }
    // a lapos rekordok inline listájának típusleírója: AUR_LIST, [K_INLINE], a field_names helyén az elem rekordtípusa
    string lista_nev = cg.cstring("lista");
    bool volt_inline = false;
    for (size_t id = 0; id < program.records.size(); id++) {
        if (lapos_rekord(program, id)) {
            volt_inline = true;
            const string& sym = program.records[id].symbol;
            types += cat(inline_lista_tipus(sym), " = private constant { i64, ptr, i64, ptr, ptr } { i64 2, ptr ", lista_nev,
                         ", i64 1, ptr @\"aur.type.", sym, "\", ptr @aur.kinds.inline }\n");
        }
    }
    if (volt_inline) types += "@aur.kinds.inline = private constant [1 x i64] [i64 6]\n";

    // modulváltozók: belső (internal) globálisok a konstans kezdőértékkel
    string globals;
    int64_t zarszam = 0;
    for (auto z : zar_sorszamok(program)) zarszam = std::max(zarszam, z + 1);
    globals += cat("@aur_zarszam = constant i64 ", zarszam, "\n");
    for (auto& g : program.globals) {
        string init = cg.const_operand(g.init);
        globals += cat(symbol(g.symbol), " = internal global ", llvm_type(g.ty), " ", init, "\n");
    }

    string functions;
    // a csak BPF-ben futó függvények (BPF-környezetet használnak) a BPF-modulba kerülnek
    for (auto& f : program.functions) {
        if (f.csak_bpf) continue;
        functions += cg.function(f);
        functions += '\n';
        if (f.is_async) { functions += task_body(f); functions += '\n'; }
    }
    // a helyben módosító klónok (a klón is kérhet újabbat)
    while (!cg.helyben_kerelmek.empty()) {
        auto [sym, k] = cg.helyben_kerelmek.back();
        cg.helyben_kerelmek.pop_back();
        const TFunction* f = nullptr;
        for (auto& ff : program.functions) if (ff.symbol == sym) { f = &ff; break; }
        if (!f) { fprintf(stderr, "ismeretlen függvény\n"); abort(); }
        cg.helyben_mod = k;
        functions += cg.function(*f);
        functions += '\n';
        cg.helyben_mod = std::nullopt;
    }
    // a függvényértékként használt nevesített függvények closure-hívási illesztői
    vector<string> thunks = std::move(cg.thunks);
    cg.thunks.clear();
    for (auto& t : thunks) { functions += t; functions += '\n'; }

    // GPU: kernelek a GPU-modulba, hívási leírók a CPU-modulba
    std::optional<string> gpu;
    if (!cg.gpu_sites.empty()) {
        vector<Site> sites = std::move(cg.gpu_sites);
        cg.gpu_sites.clear();
        GpuOutput out = gpu_emit(program, sites);
        for (size_t i = 0; i < sites.size(); i++) {
            auto& site = sites[i];
            string name = cg.cstring(gpu_kernel_name(i));
            string comb = site.op == GpuOp::Reduce ? cat("@\"aur.gpu.comb.", i, "\"") : "null";
            auto mezoszam = [&](const Ty& t) -> size_t { return t.k == TyK::Record ? program.records[t.id].fields.size() : 0; };
            size_t m1 = mezoszam(site.elem), m2 = mezoszam(site.elem2);
            int opn = site.op == GpuOp::Map ? 0 : site.op == GpuOp::Reduce ? 1 : 2;
            globals += cat("@\"aur.gpu.site.", i, "\" = private constant { ptr, ptr, ptr, i64, i64, i64, i64, ptr, ptr, i64, i64, i64 } { ptr @aur.gpu.spirv, ptr @aur.gpu.spirv.len, ptr ",
                           name, ", i64 ", opn, ", i64 ", kind(site.elem), ", i64 ", kind(site.out), ", i64 ", (int)out.uses_f64[i],
                           ", ptr @\"aur.gpu.cpu.", i, "\", ptr ", comb, ", i64 ", kind(site.elem2), ", i64 ", m1, ", i64 ", m2, " }\n");
        }
        gpu = out.ir;
    }

    string out;
    out += "; Aurela program\n";
    // a szerkesztőnek: az extern deklarációk könyvtárai (a driver ezekből készít -l kapcsolót)
    for (auto& k : program.konyvtarak) out += cat("; aurela-konyvtar: ", k, "\n");
    out += cat("source_filename = \"", escape_name(source_name), "\"\n\n");
    out += RUNTIME_DECLS;
    for (auto& [k, d] : cg.rt_decls) { out += d; out += '\n'; }
    out += '\n';
    for (auto& s : cg.statics) { out += s; out += '\n'; }
    out += types;
    out += globals;
    out += '\n';
    out += functions;
    out += '\n';
    out += TBAA_METAADAT;
    return Generated{std::move(out), std::move(gpu)};
}

// Egy `par_*` hívási hely szeletfeldolgozó függvényei (a `runtime/par.c` hívja, több szálon).
string par_ciklus(size_t index, ListOp op, const Ty& elem, const Ty& out, const string* kozvetlen) {
    auto ertek = [](const string& name, const string& raw, const Ty& t, bool sajat) -> string {
        switch (t.k) {
            case TyK::Int: case TyK::Fixed: return cat("  ", name, " = add i64 ", raw, ", 0\n");
            case TyK::Float: case TyK::F32: return cat("  ", name, " = bitcast i64 ", raw, " to double\n");
            case TyK::Bool: return cat("  ", name, " = trunc i64 ", raw, " to i1\n");
            default:
                if (sajat) return cat("  ", name, " = inttoptr i64 ", raw, " to ptr\n  call void @aur_retain(ptr ", name, ")\n");
                return cat("  ", name, " = inttoptr i64 ", raw, " to ptr\n");
        }
    };
    auto bitek = [](const string& name, const string& v, const Ty& t) -> string {
        switch (t.k) {
            case TyK::Int: case TyK::Fixed: return cat("  ", name, " = add i64 ", v, ", 0\n");
            case TyK::Float: case TyK::F32: return cat("  ", name, " = bitcast double ", v, " to i64\n");
            case TyK::Bool: return cat("  ", name, " = zext i1 ", v, " to i64\n");
            default: return cat("  ", name, " = ptrtoint ptr ", v, " to i64\n");
        }
    };
    string fp, hivott;
    if (kozvetlen) { fp = ""; hivott = *kozvetlen; }
    else { fp = "  %fpa = getelementptr inbounds i8, ptr %f, i64 16\n  %fp = load ptr, ptr %fpa\n"; hivott = "%fp"; }
    string t = llvm_type(elem);
    string u = llvm_type(out);
    string s;
    string fej = "  %j = phi i64 [ %start, %entry ], [ %j1, %loop ]\n  %c = icmp slt i64 %j, %end\n  br i1 %c, label %loop, label %done\nloop:\n";
    // a bemenő elem olvasása 64 bites mintaként (a bool lista bájtos)
    auto olvas = [&](const string& p, const string& raw, const string& idx) -> string {
        if (elem.k == TyK::Bool)
            return cat("  ", p, " = getelementptr inbounds i8, ptr %be, i64 ", idx, "\n  ", raw, ".b = load i8, ptr ", p, "\n  ", raw, " = zext i8 ", raw, ".b to i64\n");
        return cat("  ", p, " = getelementptr inbounds i64, ptr %be, i64 ", idx, "\n  ", raw, " = load i64, ptr ", p, "\n");
    };
    switch (op) {
        case ListOp::ParMap: case ListOp::ParFilter:
            s += cat("define internal void @\"aur.par.", index, "\"(ptr %f, ptr %be, ptr %ki, i64 %start, i64 %end) {\nentry:\n", fp, "  br label %cond\ncond:\n", fej);
            s += olvas("%p", "%raw", "%j");
            s += ertek("%x", "%raw", elem, true);
            s += cat("  %r = call ", u, " ", hivott, "(ptr %f, ", t, " %x)\n");
            if (op == ListOp::ParMap && out.k == TyK::Bool) {
                // a par_map bool eredménye bájtos lista; a par_filter jelzői 64 bitesek (par.c)
                s += "  %rb = zext i1 %r to i8\n  %q = getelementptr inbounds i8, ptr %ki, i64 %j\n  store i8 %rb, ptr %q\n";
            } else {
                s += bitek("%rb", "%r", out);
                s += "  %q = getelementptr inbounds i64, ptr %ki, i64 %j\n  store i64 %rb, ptr %q\n";
            }
            s += "  %j1 = add i64 %j, 1\n  br label %cond\ndone:\n  ret void\n}\n";
            break;
        case ListOp::ParReduce: {
            s += cat("define internal i64 @\"aur.par.", index, "\"(ptr %f, ptr %be, i64 %start, i64 %end) {\nentry:\n", fp);
            s += olvas("%p0", "%raw0", "%start");
            s += ertek("%x0", "%raw0", elem, true);
            s += "  %s1 = add i64 %start, 1\n  br label %cond\ncond:\n";
            s += cat("  %acc = phi ", t, " [ %x0, %entry ], [ %r, %loop ]\n");
            string fej2 = fej;
            size_t pos = fej2.find("[ %start, %entry ]");
            fej2.replace(pos, strlen("[ %start, %entry ]"), "[ %s1, %entry ]");
            s += fej2;
            s += olvas("%p", "%raw", "%j");
            s += ertek("%x", "%raw", elem, true);
            s += cat("  %r = call ", t, " ", hivott, "(ptr %f, ", t, " %acc, ", t, " %x)\n");
            s += "  %j1 = add i64 %j, 1\n  br label %cond\ndone:\n";
            s += bitek("%res", "%acc", elem);
            s += "  ret i64 %res\n}\n";
            // a részeredmények saját hivatkozások: a hívott függvény átveszi őket
            s += cat("define internal i64 @\"aur.par.comb.", index, "\"(ptr %f, i64 %a, i64 %b) {\nentry:\n", fp);
            s += ertek("%x", "%a", elem, false);
            s += ertek("%y", "%b", elem, false);
            s += cat("  %r = call ", t, " ", hivott, "(ptr %f, ", t, " %x, ", t, " %y)\n");
            s += bitek("%rb", "%r", elem);
            s += "  ret i64 %rb\n}\n";
            break;
        }
        default: abort();
    }
    return s;
}

// A CPU-s visszaesés függvényei egy GPU-hívási helyhez (a futtatókörnyezet hívja, több szálon).
string gpu_cpu_functions(size_t index, GpuOp op, const Ty& elem, const Ty& elem2, const Ty& out) {
    // a listaelemek 64 bites minták (az f32 is double-ként tárolódik); a rekordelem a lista adatában pointer
    auto conv = [](const string& name, const string& raw, const Ty& t) -> string {
        switch (t.k) {
            case TyK::Int: case TyK::Fixed: return cat("  ", name, " = add i64 ", raw, ", 0\n");
            case TyK::Float: case TyK::F32: return cat("  ", name, " = bitcast i64 ", raw, " to double\n");
            // a closure-hívás átveszi a hivatkozást: a lista eleméhez egy újat veszünk
            case TyK::Record: return cat("  ", name, " = inttoptr i64 ", raw, " to ptr\n  call void @aur_retain(ptr ", name, ")\n");
            default: return cat("  ", name, " = trunc i64 ", raw, " to i1\n");
        }
    };
    auto bits = [](const string& name, const string& v, const Ty& t) -> string {
        switch (t.k) {
            case TyK::Int: case TyK::Fixed: return cat("  ", name, " = add i64 ", v, ", 0\n");
            case TyK::Float: case TyK::F32: return cat("  ", name, " = bitcast double ", v, " to i64\n");
            default: return cat("  ", name, " = zext i1 ", v, " to i64\n");
        }
    };
    string t = llvm_type(elem);
    const char* fp = "  %fpa = getelementptr inbounds i8, ptr %f, i64 16\n  %fp = load ptr, ptr %fpa\n";
    string s;
    const char* loop_head = "  %j = phi i64 [ %start, %entry ], [ %j1, %loop ]\n  %c = icmp slt i64 %j, %end\n  br i1 %c, label %loop, label %done\nloop:\n";
    switch (op) {
        case GpuOp::Map: {
            string u = llvm_type(out);
            s += cat("define internal void @\"aur.gpu.cpu.", index, "\"(ptr %f, ptr %be, ptr %ki, i64 %start, i64 %end) {\nentry:\n", fp, "  br label %cond\ncond:\n");
            s += loop_head;
            s += "  %p = getelementptr inbounds i64, ptr %be, i64 %j\n  %raw = load i64, ptr %p\n";
            s += conv("%x", "%raw", elem);
            s += cat("  %r = call ", u, " %fp(ptr %f, ", t, " %x)\n");
            s += bits("%rb", "%r", out);
            s += "  %q = getelementptr inbounds i64, ptr %ki, i64 %j\n  store i64 %rb, ptr %q\n";
            s += "  %j1 = add i64 %j, 1\n  br label %cond\ndone:\n  ret void\n}\n";
            break;
        }
        case GpuOp::Zip: {
            string u = llvm_type(out);
            string t2 = llvm_type(elem2);
            s += cat("define internal void @\"aur.gpu.cpu.", index, "\"(ptr %f, ptr %be, ptr %ki, i64 %start, i64 %end, ptr %be2) {\nentry:\n", fp, "  br label %cond\ncond:\n");
            s += loop_head;
            s += "  %p = getelementptr inbounds i64, ptr %be, i64 %j\n  %raw = load i64, ptr %p\n";
            s += conv("%x", "%raw", elem);
            s += "  %p2 = getelementptr inbounds i64, ptr %be2, i64 %j\n  %raw2 = load i64, ptr %p2\n";
            s += conv("%y", "%raw2", elem2);
            s += cat("  %r = call ", u, " %fp(ptr %f, ", t, " %x, ", t2, " %y)\n");
            s += bits("%rb", "%r", out);
            s += "  %q = getelementptr inbounds i64, ptr %ki, i64 %j\n  store i64 %rb, ptr %q\n";
            s += "  %j1 = add i64 %j, 1\n  br label %cond\ndone:\n  ret void\n}\n";
            break;
        }
        case GpuOp::Reduce:
            s += cat("define internal i64 @\"aur.gpu.cpu.", index, "\"(ptr %f, ptr %be, i64 %start, i64 %end) {\nentry:\n", fp);
            s += "  %p0 = getelementptr inbounds i64, ptr %be, i64 %start\n  %raw0 = load i64, ptr %p0\n";
            s += conv("%x0", "%raw0", elem);
            s += "  %s1 = add i64 %start, 1\n  br label %cond\ncond:\n";
            s += cat("  %acc = phi ", t, " [ %x0, %entry ], [ %r, %loop ]\n");
            s += "  %j = phi i64 [ %s1, %entry ], [ %j1, %loop ]\n  %c = icmp slt i64 %j, %end\n  br i1 %c, label %loop, label %done\nloop:\n";
            s += "  %p = getelementptr inbounds i64, ptr %be, i64 %j\n  %raw = load i64, ptr %p\n";
            s += conv("%x", "%raw", elem);
            s += cat("  %r = call ", t, " %fp(ptr %f, ", t, " %acc, ", t, " %x)\n");
            s += "  %j1 = add i64 %j, 1\n  br label %cond\ndone:\n";
            s += bits("%res", "%acc", elem);
            s += "  ret i64 %res\n}\n";
            s += cat("define internal i64 @\"aur.gpu.comb.", index, "\"(ptr %f, i64 %a, i64 %b) {\nentry:\n", fp);
            s += conv("%x", "%a", elem);
            s += conv("%y", "%b", elem);
            s += cat("  %r = call ", t, " %fp(ptr %f, ", t, " %x, ", t, " %y)\n");
            s += bits("%rb", "%r", elem);
            s += "  ret i64 %rb\n}\n";
            break;
    }
    return s;
}

Codegen::Codegen(const TProgram& p) : program(p) {
    for (auto& f : p.functions) {
        vector<Ty> ps;
        for (auto id : f.params) ps.push_back(f.locals[id].ty);
        signatures[f.symbol] = {std::move(ps), f.ret};
    }
    global_zar = zar_sorszamok(p);
}

// ---- alacsony szintű kibocsátás ----
string Codegen::tmp() { tmp_count++; return "%t" + std::to_string(tmp_count); }

string Codegen::label(const string& base) { label_count++; return base + "." + std::to_string(label_count); }

void Codegen::emit(const string& line) { body += "  "; body += line; body += '\n'; }

// Új temporális értéket kibocsátó utasítás: `%tN = <instr>`.
string Codegen::emit_tmp(const string& instr) {
    string t = tmp();
    emit(t + " = " + instr);
    return t;
}

void Codegen::terminate(const string& line) { emit(line); terminated = true; }

void Codegen::start_block(const string& lbl) {
    body += lbl; body += ":\n";
    current_label = lbl;
    terminated = false;
}

void Codegen::retain(const string& v) { emit("call void @aur_retain(ptr " + v + ")"); }

void Codegen::release(const string& v) { emit("call void @aur_release(ptr " + v + ")"); }

// ---- statikus adatok ----

// Az ennes típusleírója (rekordfajta üres névvel; a mezőfajták szerint gyorsítótárazva).
string Codegen::ennes_leiro(const vector<Ty>& tys) {
    vector<int64_t> fajtak;
    for (auto& t : tys) fajtak.push_back(kind(t));
    string key = "ennes:[";
    for (size_t i = 0; i < fajtak.size(); i++) { if (i) key += ", "; key += std::to_string(fajtak[i]); }
    key += "]";
    auto it = static_cache.find(key);
    if (it != static_cache.end()) return it->second;
    size_t n = tys.size();
    string nev = cstring("");
    vector<string> nevek;
    for (size_t i = 0; i < n; i++) nevek.push_back("ptr " + cstring(std::to_string(i)));
    size_t id = statics.size();
    string g = cat("@\"aur.ennes.", id, "\"");
    vector<string> kinds;
    for (auto k : fajtak) kinds.push_back("i64 " + std::to_string(k));
    statics.push_back(cat("@\"aur.ennes.", id, ".nevek\" = private constant [", n, " x ptr] [", join(nevek, ", "), "]"));
    statics.push_back(cat("@\"aur.ennes.", id, ".fajtak\" = private constant [", n, " x i64] [", join(kinds, ", "), "]"));
    statics.push_back(cat(g, " = private constant { i64, ptr, i64, ptr, ptr } { i64 1, ptr ", nev, ", i64 ", n, ", ptr @\"aur.ennes.", id,
                          ".nevek\", ptr @\"aur.ennes.", id, ".fajtak\" }"));
    static_cache[key] = g;
    return g;
}

// Nullával lezárt C-szöveg (típusleírókhoz).
string Codegen::cstring(const string& s) {
    string key = "cstr:" + s;
    auto it = static_cache.find(key);
    if (it != static_cache.end()) return it->second;
    string name = "@.cstr." + std::to_string(statics.size());
    statics.push_back(cat(name, " = private unnamed_addr constant [", s.size() + 1, " x i8] c\"", encode_bytes(s), "\\00\""));
    static_cache[key] = name;
    return name;
}

// Konstans érték IR-operandusa (statikus objektumnál a globális neve).
string Codegen::const_operand(const ConstVal& c) {
    switch (c.k) {
        case CVK::Int: case CVK::Fixed: return std::to_string(c.i);
        case CVK::Float: case CVK::F32: return float_literal(c.f);
        case CVK::Bool: return c.b ? "true" : "false";
        case CVK::Func: return fn_object(c.s);
        default: return static_object(c);
    }
}

// Konstans érték 8 bájtos objektumon belüli alakja (`i64 ...` vagy `ptr ...`).
string Codegen::const_slot(const ConstVal& c) {
    switch (c.k) {
        case CVK::Int: case CVK::Fixed: return "i64 " + std::to_string(c.i);
        case CVK::Float: case CVK::F32: { int64_t b; memcpy(&b, &c.f, 8); return "i64 " + std::to_string(b); }
        case CVK::Bool: return c.b ? "i64 1" : "i64 0";
        case CVK::Func: return "ptr " + fn_object(c.s);
        default: return "ptr " + static_object(c);
    }
}

static string elso_szo(const string& s) { return s.substr(0, s.find(' ')); }

// Halhatatlan (rc = -1) statikus objektum: string-, lista- vagy rekordliterál.
string Codegen::static_object(const ConstVal& c) {
    string key = "obj:" + cv_key(c);
    auto it = static_cache.find(key);
    if (it != static_cache.end()) return it->second;
    string def;
    switch (c.k) {
        case CVK::Str:
            def = cat("{ i64, ptr, i64, [", c.s.size() + 1, " x i8] } { i64 -1, ptr @aur_string_type, i64 ", c.s.size(), ", [", c.s.size() + 1, " x i8] c\"", encode_bytes(c.s), "\\00\" }");
            break;
        // atom: a stringgel azonos elrendezés, saját típusleíró; nevenként egy példány
        case CVK::Atom:
            def = cat("{ i64, ptr, i64, [", c.s.size() + 1, " x i8] } { i64 -1, ptr @aur_atom_type, i64 ", c.s.size(), ", [", c.s.size() + 1, " x i8] c\"", encode_bytes(c.s), "\\00\" }");
            break;
        case CVK::List:
            if (lapos_elem(program, c.t1) && !c.elems.empty()) {
                // lapos rekordok literál-listája: az elemek teljes rekordobjektumként (rc = 1) a lista adatában
                string desc = type_desc(program.records[c.t1.id].symbol);
                string elemtipus;
                vector<string> elemek;
                for (auto& itm : c.elems) {
                    vector<string> slots_;
                    for (auto& f : itm.elems) slots_.push_back(const_slot(f));
                    vector<string> tipusok;
                    for (auto& sl : slots_) tipusok.push_back(elso_szo(sl));
                    elemtipus = "{ i64, ptr, " + join(tipusok, ", ") + " }";
                    elemek.push_back(cat(elemtipus, " { i64 1, ptr ", desc, ", ", join(slots_, ", "), " }"));
                }
                string data_name = "@.data." + std::to_string(statics.size());
                statics.push_back(cat(data_name, " = private constant [", c.elems.size(), " x ", elemtipus, "] [", join(elemek, ", "), "]"));
                size_t n = c.elems.size();
                def = cat("{ i64, ptr, i64, i64, ptr } { i64 -1, ptr ", list_type_desc(program, c.t1), ", i64 ", n, ", i64 ", n, ", ptr ", data_name, " }");
            } else {
                vector<string> slots_;
                for (auto& i : c.elems) slots_.push_back(const_slot(i));
                string data;
                if (c.elems.empty()) data = "null";
                else {
                    data = "@.data." + std::to_string(statics.size());
                    // a bool lista adata bájtos (`i64 0` / `i64 1` → `i8 0` / `i8 1`)
                    string ty;
                    if (c.t1.k == TyK::Bool) {
                        ty = "i8";
                        for (auto& sl : slots_) sl.replace(sl.find("i64"), 3, "i8");
                    } else ty = c.t1.is_ref() ? "ptr" : "i64";
                    statics.push_back(cat(data, " = private constant [", c.elems.size(), " x ", ty, "] [", join(slots_, ", "), "]"));
                }
                size_t n = c.elems.size();
                def = cat("{ i64, ptr, i64, i64, ptr } { i64 -1, ptr ", list_type_desc(program, c.t1), ", i64 ", n, ", i64 ", n, ", ptr ", data, " }");
            }
            break;
        case CVK::EmptyMap: {
            string desc = map_type_desc(c.t1, c.t2);
            def = cat("{ i64, ptr, i64, i64, i64, ptr, ptr, i64 } { i64 -1, ptr ", desc, ", i64 0, i64 0, i64 0, ptr null, ptr null, i64 0 }");
            break;
        }
        case CVK::Record: {
            vector<string> slots_;
            for (auto& f : c.elems) slots_.push_back(const_slot(f));
            vector<string> tipusok;
            for (auto& sl : slots_) tipusok.push_back(elso_szo(sl));
            def = cat("{ i64, ptr, ", join(tipusok, ", "), " } { i64 -1, ptr ", type_desc(program.records[c.t1.id].symbol), ", ", join(slots_, ", "), " }");
            break;
        }
        default: fprintf(stderr, "nem objektum\n"); abort();
    }
    string name = "@.obj." + std::to_string(statics.size());
    statics.push_back(name + " = private global " + def);
    static_cache[key] = name;
    return name;
}

// Nevesített függvény mint érték: statikus closure-objektum egy illesztőfüggvénnyel, amely a closure-hívási
// konvenciót (első paraméter a környezet) a sima hívásra alakítja.
string Codegen::fn_object(const string& func) {
    string key = "fnobj:" + func;
    auto it = static_cache.find(key);
    if (it != static_cache.end()) return it->second;
    auto [params, ret] = signatures.at(func);
    string thunk = "@\"aur.thunk." + escape_name(func) + "\"";
    vector<string> decl;
    for (size_t i = 0; i < params.size(); i++) decl.push_back(cat(llvm_type(params[i]), " %a", i));
    string args = join(decl, ", ");
    string call = cat("call ", llvm_type(ret), " ", symbol(func), "(", args, ")");
    string bd = ret.k == TyK::Void ? cat("  ", call, "\n  ret void\n") : cat("  %r = ", call, "\n  ret ", llvm_type(ret), " %r\n");
    string sep = decl.empty() ? "" : ", ";
    thunks.push_back(cat("define internal ", llvm_type(ret), " ", thunk, "(ptr %env", sep, args, ") {\nentry:\n", bd, "}\n"));
    string name = closure0_object(thunk);
    static_cache[key] = name;
    return name;
}

// Környezet nélküli, halhatatlan closure-objektum egy closure-konvenciójú függvényhez.
string Codegen::closure0_object(const string& fn_symbol) {
    string key = "cl0:" + fn_symbol;
    auto it = static_cache.find(key);
    if (it != static_cache.end()) return it->second;
    string name = "@.fn." + std::to_string(statics.size());
    statics.push_back(cat(name, " = private global { i64, ptr, ptr } { i64 -1, ptr @aur_closure0_type, ptr ", fn_symbol, " }"));
    static_cache[key] = name;
    return name;
}

// Szótár típusleírója a kulcs és az érték fajtája szerint.
string Codegen::map_type_desc(const Ty& k, const Ty& v) {
    string key = cat("maptype:", kind(k), ":", kind(v));
    auto it = static_cache.find(key);
    if (it != static_cache.end()) return it->second;
    string lbl = cstring("szotar");
    string kinds = "@.mapkinds." + std::to_string(statics.size());
    statics.push_back(cat(kinds, " = private constant [2 x i64] [i64 ", kind(k), ", i64 ", kind(v), "]"));
    string name = "@.maptype." + std::to_string(statics.size());
    statics.push_back(cat(name, " = private constant { i64, ptr, i64, ptr, ptr } { i64 6, ptr ", lbl, ", i64 2, ptr null, ptr ", kinds, " }"));
    static_cache[key] = name;
    return name;
}

// Elkapott változókat tartalmazó closure típusleírója (a felszabadításhoz).
string Codegen::closure_type_desc(const string& func, const vector<TExpr>& captures) {
    string key = "cltype:" + func;
    auto it = static_cache.find(key);
    if (it != static_cache.end()) return it->second;
    string fn_name = cstring("fn");
    vector<string> kinds{"i64 0"};  // a függvénymutató nem objektum
    for (auto& c : captures) kinds.push_back("i64 " + std::to_string(kind(c.ty)));
    size_t n = kinds.size();
    string kinds_name = "@.clkinds." + std::to_string(statics.size());
    statics.push_back(cat(kinds_name, " = private constant [", n, " x i64] [", join(kinds, ", "), "]"));
    string name = "@\"aur.cltype." + escape_name(func) + "\"";
    statics.push_back(cat(name, " = private constant { i64, ptr, i64, ptr, ptr } { i64 3, ptr ", fn_name, ", i64 ", n, ", ptr null, ptr ", kinds_name, " }"));
    static_cache[key] = name;
    return name;
}

// ---- függvények ----

string Codegen::function(const TFunction& f) {
    body.clear();
    extra_allocas.clear();
    tmp_count = 0;
    label_count = 0;
    current_label = "entry";
    terminated = false;
    is_main = f.is_main;
    local_tys.clear();
    for (auto& l : f.locals) local_tys.push_back(l.ty);

    // minden változónak egy veremhely; a referencia típusúak null-lal indulnak, így kilépéskor mind elengedhető
    string allocas;
    slots.clear();
    for (size_t i = 0; i < f.locals.size(); i++) {
        auto& l = f.locals[i];
        string slot = cat("%\"v.", escape_name(l.name), ".", i, "\"");
        allocas += cat("  ", slot, " = alloca ", llvm_type(l.ty), "\n");
        if (l.ty.is_ref()) allocas += cat("  store ptr null, ptr ", slot, "\n");
        slots.push_back(slot);
    }

    vector<string> param_list;
    if (f.env) param_list.push_back("ptr %env");
    for (auto id : f.params) {
        string ty = llvm_type(f.locals[id].ty);
        string incoming = "%\"p." + escape_name(f.locals[id].name) + "\"";
        param_list.push_back(ty + " " + incoming);
        string slot = slots[id];
        emit(cat("store ", ty, " ", incoming, ", ptr ", slot));
    }
    // lambda: az elkapott értékek átmásolása a környezetből saját helyi változókba
    if (f.env) {
        for (size_t k = 0; k < f.env->size(); k++) {
            size_t id = (*f.env)[k];
            Ty ty = f.locals[id].ty;
            string addr = emit_tmp(cat("getelementptr inbounds i8, ptr %env, i64 ", HEADER + 8 + 8 * k));
            string v = load_slot(addr, ty);
            if (ty.is_ref()) retain(v);
            string slot = slots[id];
            emit(cat("store ", llvm_type(ty), " ", v, ", ptr ", slot));
        }
    }

    // COW-egyediség a függvény elején azokra a paraméterekre, amelyeket a törzs csak belülről ír és nem ad tovább
    egyedi.clear();
    // helyben módosító klón: a k-adik paraméter a lista memóriájában élő, mindig egyedi elem
    if (helyben_mod) egyedi.insert(f.params[*helyben_mod]);
    for (size_t id : egyedi_jeloltek(f.body, nullptr)) {
        bool param = false;
        for (auto p : f.params) if (p == id) param = true;
        if (param && f.locals[id].ty.is_ref() && !egyedi.count(id)) egyedive(id);
    }

    // a main előtt a modulok init blokkjai, a betöltés sorrendjében (a main zárjai előtt)
    if (f.is_main) for (auto& init : program.initek) emit("call void " + symbol(init) + "()");

    // a használt modulváltozók moduljainak zárja, csökkenő sorszám szerint (holtpontmentes)
    std::set<size_t> hasznalt;
    for (auto& s : f.body) hasznalt_globalisok(s, hasznalt);
    vector<int64_t> zs;
    for (auto g : hasznalt) zs.push_back(global_zar[g]);
    std::sort(zs.begin(), zs.end(), [](int64_t a, int64_t b) { return a > b; });
    zs.erase(std::unique(zs.begin(), zs.end()), zs.end());
    for (auto z : zs) emit(cat("call void @aur_state_lock(i64 ", z, ")"));
    zarak = zs;
    atiranyitasok.clear();

    block(f.body);

    if (!terminated) {
        release_locals();
        if (f.ret.k == TyK::Void) terminate("ret void");
        else terminate("unreachable");  // a típusellenőrző garantálja, hogy ide nem juthat a vezérlés
    }

    // a teljes program egy LLVM modul, így a main-en kívül minden belső (internal) lehet
    string linkage, ret, name;
    if (f.is_main) { linkage = ""; ret = "void"; name = "@aur_user_main"; }
    else if (helyben_mod) { linkage = "internal "; ret = llvm_type(f.ret); name = helyben_nev(f.symbol, *helyben_mod); }
    else { linkage = "internal "; ret = llvm_type(f.ret); name = symbol(f.symbol); }
    return cat("define ", linkage, ret, " ", name, "(", join(param_list, ", "), ") {\nentry:\n", allocas + extra_allocas, body, "}\n");
}

// Visszatérés előtt: a helyi változók elengedése, az átirányítások visszaállítása és a modulzárak elengedése.
void Codegen::release_locals() { release_locals_kiveve(std::nullopt); }

// `kiveve`: a `return x`-szel kimozgatott változó (az értéke a hívóé lesz, nem engedjük el).
void Codegen::release_locals_kiveve(optional<size_t> kiveve) {
    if (!atiranyitasok.empty()) emit("call void @aur_io_atiranyit_vissza(i64 " + atiranyitasok.front() + ")");
    for (size_t i = 0; i < slots.size(); i++) {
        if (local_tys[i].is_ref() && !(kiveve && *kiveve == i)) {
            string slot = slots[i];
            string v = emit_tmp("load ptr, ptr " + slot);
            release(v);
        }
    }
    vector<int64_t> zs = zarak;
    for (auto it = zs.rbegin(); it != zs.rend(); ++it) emit(cat("call void @aur_state_unlock(i64 ", *it, ")"));
}

// ---- utasítások ----

void Codegen::block(const vector<TStmt>& stmts) { for (auto& s : stmts) statement(s); }

void Codegen::statement(const TStmt& stmt) {
    if (stmt.kind == TSK::Sor) { sor = stmt.line; return; }
    if (terminated) {
        // `return` utáni (elérhetetlen) kód: új blokkba kerül, hogy az IR érvényes maradjon
        string dead = label("dead");
        start_block(dead);
    }
    switch (stmt.kind) {
        case TSK::Sor: break;
        case TSK::Store: {
            const TPlace& place = *stmt.place;
            const TExpr& value = *stmt.e;
            if (auto kk = athelyezheto(place, value)) {
                // áthelyezés: `x = f(x)` / `xs[i] = f(xs[i])` – az érték hivatkozásnövelés nélkül kerül a hívotthoz
                size_t k = *kk;
                const string& func = value.s;
                const auto& args = value.args;
                string addr = place_addr(place, true, false);
                string kivett = emit_tmp("load ptr, ptr " + addr);
                // lapos rekord lista eleme: helyben csak akkor, ha a hívott a paraméterét nem adja tovább
                bool inl = inline_elem_hely(program, place);
                bool helyben = inl && helyben_modosito(func, k);
                string atadott = (inl && !helyben) ? emit_tmp("call ptr @aur_rekord_masolat(ptr " + kivett + ")") : kivett;
                vector<string> list;
                for (size_t j = 0; j < args.size(); j++) {
                    string v = j == k ? atadott : expr(args[j]);
                    list.push_back(llvm_type(args[j].ty) + " " + v);
                }
                string hivott;
                if (helyben) {
                    // a klón nem ellenőrzi a paramétert, és minden ága magát a paramétert adja vissza
                    if (helyben_kesz.insert({func, k}).second) helyben_kerelmek.emplace_back(func, k);
                    hivott = helyben_nev(func, k);
                } else hivott = symbol(func);
                string r = emit_tmp(cat("call ptr ", hivott, "(", join(list, ", "), ")"));
                if (helyben) {}
                else if (inl) emit(cat("call void @aur_rekord_vissza(ptr ", kivett, ", ptr ", r, ")"));
                else emit(cat("store ptr ", r, ", ptr ", addr));
                break;
            }
            string v = expr(value);
            // bool lista eleme: `xs[i] = b` (az utolsó lépés index, az érték bool)
            bool bool_elem = value.ty.k == TyK::Bool && !place.path.empty() && place.path.back().k == AccK::Index;
            bool inline_elem = inline_elem_hely(program, place);
            string addr = place_addr(place, true, bool_elem);
            bool in_object = !place.path.empty();
            if (bool_elem) store_bajt(addr, v);
            else if (inline_elem) {
                // lapos rekord lista eleme: a mezők bemásolása, az érték elengedése
                string elem = emit_tmp("load ptr, ptr " + addr);
                emit(cat("call void @aur_rekord_vissza(ptr ", elem, ", ptr ", v, ")"));
            } else if (value.ty.is_ref()) {
                string old = emit_tmp("load ptr, ptr " + addr);
                emit(cat("store ptr ", v, ", ptr ", addr));
                release(old);
            } else if (in_object) store_slot(addr, v, value.ty);
            else emit(cat("store ", llvm_type(value.ty), " ", v, ", ptr ", addr));
            break;
        }
        case TSK::Expr: {
            string v = expr(*stmt.e);
            if (stmt.e->ty.is_ref()) release(v);
            break;
        }
        case TSK::Atiranyit: {
            // célonként megnyitás + dup2; az első hívás adja a visszaállítás mélységét
            optional<string> elso;
            for (auto& c : stmt.celok) {
                string cc = expr(*c.cel);
                string d = emit_tmp(cat("call i64 @aur_io_atiranyit(i64 ", c.fd, ", ptr ", cc, ", i64 ", (int)c.hozzafuz, ", i64 ", stmt.line, ")"));
                release(cc);
                if (!elso) elso = d;
            }
            string d = *elso;
            atiranyitasok.push_back(d);
            statement(*stmt.inner);
            atiranyitasok.pop_back();
            if (!terminated) emit("call void @aur_io_atiranyit_vissza(i64 " + d + ")");
            break;
        }
        case TSK::Return: {
            // `return x` helyi hivatkozásos változóval: mozgatás – retain nélkül adjuk vissza, a helyét kinullázzuk
            if (stmt.has_e && stmt.e->kind == XK::Local && local_tys[stmt.e->id].is_ref()) {
                size_t id = stmt.e->id;
                string slot = slots[id];
                string v = emit_tmp("load ptr, ptr " + slot);
                release_locals_kiveve(id);
                terminate("ret ptr " + v);
                break;
            }
            optional<string> v;
            if (stmt.has_e) v = expr(*stmt.e);
            release_locals();
            if (v) terminate(cat("ret ", llvm_type(stmt.e->ty), " ", *v));
            else terminate("ret void");
            break;
        }
        case TSK::While: {
            // a ciklusban csak belülről írt, tovább nem adott helyi objektumok: egyszer, előtte egyedivé
            vector<size_t> ujak;
            for (size_t id : egyedi_jeloltek(stmt.body, &*stmt.e)) {
                if (local_tys[id].is_ref() && !egyedi.count(id)) { egyedive(id); ujak.push_back(id); }
            }
            string cond_l = label("while.cond");
            string body_l = label("while.body");
            string end_l = label("while.end");
            terminate("br label %" + cond_l);
            start_block(cond_l);
            string c = expr(*stmt.e);
            terminate(cat("br i1 ", c, ", label %", body_l, ", label %", end_l));
            start_block(body_l);
            loops.emplace_back(cond_l, end_l);
            block(stmt.body);
            loops.pop_back();
            if (!terminated) terminate("br label %" + cond_l);
            start_block(end_l);
            // a ciklus után a változó megint megosztottá válhat
            for (auto id : ujak) egyedi.erase(id);
            break;
        }
        case TSK::Break: terminate("br label %" + loops.back().second); break;
        case TSK::Continue: terminate("br label %" + loops.back().first); break;
        case TSK::If: {
            string end_l = label("if.end");
            for (auto& [cond, bd] : stmt.branches) {
                string then_l = label("if.then");
                string next_l = label("if.next");
                string c = expr(cond);
                terminate(cat("br i1 ", c, ", label %", then_l, ", label %", next_l));
                start_block(then_l);
                block(bd);
                if (!terminated) terminate("br label %" + end_l);
                start_block(next_l);
            }
            block(stmt.else_body);
            if (!terminated) terminate("br label %" + end_l);
            start_block(end_l);
            break;
        }
    }
}

// ---- helyek (írás) ----

// A hely címe. Az út mentén minden objektumot egyedivé tesz (copy-on-write), és a (esetleg új) objektumot
// visszaírja a tartalmazó helyre.
string Codegen::place_addr(const TPlace& place, bool create, bool bool_elem) {
    string addr = place.root.global ? symbol(program.globals[place.root.id].symbol) : slots[place.root.id];
    vector<Ty> tipusok = hely_tipusok(program, place);
    bool local_root_egyedi = !place.root.global && egyedi.count(place.root.id);
    for (size_t n = 0; n < place.path.size(); n++) {
        const Access& access = place.path[n];
        string obj = emit_tmp("load ptr, ptr " + addr);
        // lapos rekord lista indexe: az elem maga egy rekordobjektum a lista adatában (fejléce rc = 1)
        if (access.k == AccK::Index && inline_lista(program, tipusok[n])) {
            bool igazolt = n == 0 && local_root_egyedi;
            string lista;
            if (igazolt) lista = obj;
            else {
                string u = emit_tmp("call ptr @aur_unique(ptr " + obj + ")");
                emit(cat("store ptr ", u, ", ptr ", addr));
                lista = u;
            }
            string i = expr(*access.e);
            Ty lista_ty = tipusok[n];
            string elem = inline_elem_cim(lista, lista_ty, i, access.idx);
            string t = tmp();
            extra_allocas += cat("  ", t, " = alloca ptr\n");
            emit(cat("store ptr ", elem, ", ptr ", t));
            addr = t;
            continue;
        }
        // az igazoltan egyedi helyi változó objektumán nem kell újra ellenőrizni (`egyedi_jeloltek`)
        bool igazolt = n == 0 && local_root_egyedi;
        string uniq;
        if (igazolt) uniq = obj;
        else {
            string u = emit_tmp("call ptr @aur_unique(ptr " + obj + ")");
            emit(cat("store ptr ", u, ", ptr ", addr));
            uniq = u;
        }
        switch (access.k) {
            case AccK::Field: addr = field_addr(uniq, access.idx); break;
            case AccK::Index: {
                string i = expr(*access.e);
                const char* f = (bool_elem && n == place.path.size() - 1) ? "aur_list_at_b" : "aur_list_at";
                addr = emit_tmp(cat("call ptr @", f, "(ptr ", uniq, ", i64 ", i, ", i64 ", access.idx, ")"));
                break;
            }
            case AccK::MapKey: {
                string k = expr(*access.e);
                string bits = to_bits(k, access.e->ty);
                bool cr = create && n == place.path.size() - 1;
                string a = emit_tmp(cat("call ptr @aur_map_slot(ptr ", uniq, ", i64 ", bits, ", i64 ", (int)cr, ", i64 ", access.idx, ")"));
                // a szótár saját példányt tart a kulcsból
                if (access.e->ty.is_ref()) release(k);
                addr = a;
                break;
            }
        }
    }
    return addr;
}

// A helyen tárolt objektum (lista) egyedivé tétele módosítás előtt.
string Codegen::place_unique_object(const TPlace& place) {
    string addr = place_addr(place, false, false);
    string obj = emit_tmp("load ptr, ptr " + addr);
    if (place.path.empty() && !place.root.global && egyedi.count(place.root.id)) return obj;
    string u = emit_tmp("call ptr @aur_unique(ptr " + obj + ")");
    emit(cat("store ptr ", u, ", ptr ", addr));
    return u;
}

// Lapos rekord lista elemének címe (kölcsönzött rekordobjektum): a határellenőrzés és a cím számítása itt, az IR-ben.
string Codegen::inline_elem_cim(const string& lista, const Ty& lista_ty, const string& i, size_t line) {
    const Ty& e = lista_ty.a[0];
    size_t meret = HEADER + 8 * program.records[e.id].fields.size();
    string len_addr = emit_tmp(cat("getelementptr inbounds i8, ptr ", lista, ", i64 ", HEADER));
    string len = emit_tmp(cat("load i64, ptr ", len_addr, ", !tbaa ", TBAA_LISTA_FEJ));
    string ok = emit_tmp(cat("icmp ult i64 ", i, ", ", len));
    string jo_l = label("index.ok");
    string rossz_l = label("index.hiba");
    terminate(cat("br i1 ", ok, ", label %", jo_l, ", label %", rossz_l));
    start_block(rossz_l);
    emit(cat("call void @aur_list_hatar(ptr ", lista, ", i64 ", i, ", i64 ", line, ")"));
    terminate("unreachable");
    start_block(jo_l);
    string data_addr = emit_tmp(cat("getelementptr inbounds i8, ptr ", lista, ", i64 ", HEADER + 16));
    string data = emit_tmp(cat("load ptr, ptr ", data_addr, ", !tbaa ", TBAA_LISTA_FEJ));
    string off = emit_tmp(cat("mul nuw nsw i64 ", i, ", ", meret));
    return emit_tmp(cat("getelementptr inbounds i8, ptr ", data, ", i64 ", off));
}

// Menekülés-elemzés (3.6): a `func` függvény a `k`-adik paraméterét helyben módosíthatja-e.
bool Codegen::helyben_modosito(const string& func, size_t k) {
    const TFunction* f = nullptr;
    for (auto& ff : program.functions) if (ff.symbol == func) { f = &ff; break; }
    if (!f) return false;
    if (f->is_async || f->env || k >= f->params.size()) return false;
    size_t id = f->params[k];
    if (f->ret != f->locals[id].ty) return false;
    Gyujt g = gyujt(f->body, nullptr);
    if (g.visszaadott.empty()) return false;
    for (auto& v : g.visszaadott) if (!(v && *v == id)) return false;
    if (g.kizart.count(id)) return false;
    size_t osszes = g.osszes.count(id) ? g.osszes[id] : 0;
    size_t kolcson = g.kolcson.count(id) ? g.kolcson[id] : 0;
    return osszes <= kolcson;
}

// A helyi változó objektumának egyedivé tétele most, és felvétele az igazoltan egyediek közé.
void Codegen::egyedive(size_t id) {
    string slot = slots[id];
    string obj = emit_tmp("load ptr, ptr " + slot);
    string u = emit_tmp("call ptr @aur_unique_n(ptr " + obj + ")");
    emit(cat("store ptr ", u, ", ptr ", slot));
    egyedi.insert(id);
}

string Codegen::field_addr(const string& obj, size_t idx) {
    return emit_tmp(cat("getelementptr inbounds i8, ptr ", obj, ", i64 ", HEADER + 8 * idx));
}

// Érték olvasása 8 bájtos objektumhelyről.
string Codegen::load_slot(const string& addr, const Ty& ty) {
    if (ty.k == TyK::Bool) {
        string v = emit_tmp("load i64, ptr " + addr);
        return emit_tmp(cat("trunc i64 ", v, " to i1"));
    }
    return emit_tmp(cat("load ", llvm_type(ty), ", ptr ", addr, tbaa(ty)));
}

// A bool lista eleme (1 bájt, 0 / 1) → i1.
string Codegen::load_bajt(const string& addr) {
    string v = emit_tmp("load i8, ptr " + addr);
    return emit_tmp(cat("trunc i8 ", v, " to i1"));
}

// i1 → a bool lista eleme (1 bájt).
void Codegen::store_bajt(const string& addr, const string& v) {
    string w = emit_tmp(cat("zext i1 ", v, " to i8"));
    emit(cat("store i8 ", w, ", ptr ", addr));
}

// Érték írása 8 bájtos objektumhelyre.
void Codegen::store_slot(const string& addr, const string& v, const Ty& ty) {
    if (ty.k == TyK::Bool) {
        string w = emit_tmp(cat("zext i1 ", v, " to i64"));
        emit(cat("store i64 ", w, ", ptr ", addr));
    } else {
        emit(cat("store ", llvm_type(ty), " ", v, ", ptr ", addr, tbaa(ty)));
    }
}

// Érték → 64 bites minta (listaelemként való tároláshoz).
string Codegen::to_bits(const string& v, const Ty& ty) {
    switch (ty.k) {
        case TyK::Int: case TyK::Fixed: return v;
        case TyK::Float: case TyK::F32: return emit_tmp(cat("bitcast double ", v, " to i64"));
        case TyK::Bool: return emit_tmp(cat("zext i1 ", v, " to i64"));
        default: return emit_tmp(cat("ptrtoint ptr ", v, " to i64"));
    }
}

string Codegen::from_bits(const string& bits, const Ty& ty) {
    switch (ty.k) {
        case TyK::Int: case TyK::Fixed: return bits;
        case TyK::Float: case TyK::F32: return emit_tmp(cat("bitcast i64 ", bits, " to double"));
        case TyK::Bool: return emit_tmp(cat("trunc i64 ", bits, " to i1"));
        default: return emit_tmp(cat("inttoptr i64 ", bits, " to ptr"));
    }
}

// Csak olvasáshoz: helyi változót retain nélkül ad vissza. A második érték jelzi, hogy használat után el kell-e engedni.
std::pair<string, bool> Codegen::expr_borrowed(const TExpr& e) {
    if (e.kind == XK::Local) {
        string slot = slots[e.id];
        string v = emit_tmp(cat("load ", llvm_type(e.ty), ", ptr ", slot));
        return {v, false};
    }
    string v = expr(e);
    return {v, e.ty.is_ref()};
}

void Codegen::drop_temp(const string& v, bool owned) { if (owned) release(v); }
