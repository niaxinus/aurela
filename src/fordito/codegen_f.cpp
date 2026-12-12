// Kódgenerátor, 3. rész: futtatókörnyezeti hívások, listaműveletek, számtani műveletek.
#include <cerrno>
#include <cstdlib>
#include "codegen_int.hpp"

static string join(const vector<string>& v, const string& sep) {
    string r;
    for (size_t i = 0; i < v.size(); i++) { if (i) r += sep; r += v[i]; }
    return r;
}

// Csak olvasó futtatókörnyezeti függvény hívása (`aur_<func>`). Az objektum argumentumokat
// kölcsönadja; a bool i64-ként megy át és jön vissza.
string Codegen::rt_call(const string& func, const vector<TExpr>& args, uint32_t bits, const Ty& ret) {
    vector<string> list, decl;
    vector<std::pair<string, bool>> temps;
    for (size_t i = 0; i < args.size(); i++) {
        auto& a = args[i];
        auto [v, owned] = expr_borrowed(a);
        temps.emplace_back(v, owned);
        if (bits & (1u << i)) {
            string b = to_bits(v, a.ty);
            list.push_back("i64 " + b);
            decl.push_back("i64");
        } else if (a.ty.k == TyK::Bool) {
            string w = emit_tmp(cat("zext i1 ", v, " to i64"));
            list.push_back("i64 " + w);
            decl.push_back("i64");
        } else {
            list.push_back(llvm_type(a.ty) + " " + v);
            decl.push_back(llvm_type(a.ty));
        }
    }
    bool ret_bits = (bits & RET_BITS) != 0;
    string ret_ll = (ret.k == TyK::Bool || ret_bits) ? "i64" : llvm_type(ret);
    if (!rt_decls.count(func)) rt_decls[func] = cat("declare ", ret_ll, " @aur_", func, "(", join(decl, ", "), ")");
    string call = cat("call ", ret_ll, " @aur_", func, "(", join(list, ", "), ")");
    string result;
    if (ret.k == TyK::Void) emit(call);
    else if (ret_bits) { string r = emit_tmp(call); result = from_bits(r, ret); }
    else if (ret.k == TyK::Bool) { string r = emit_tmp(call); result = emit_tmp(cat("icmp ne i64 ", r, ", 0")); }
    else result = emit_tmp(call);
    // a futtatókörnyezet a szótár oszlopából rekordmutatók listáját készíti: lapos rekordnál
    // inline listává alakítjuk (a többi listát visszaadó RtCall a bemenet típusát őrzi)
    if (ret.k == TyK::List && (func == "map_values" || func == "map_keys") && lapos_elem(program, ret.a[0])) {
        string desc = list_type_desc(program, ret.a[0]);
        result = emit_tmp(cat("call ptr @aur_lista_laposit(ptr ", result, ", ptr ", desc, ")"));
    }
    for (auto& [v, owned] : temps) drop_temp(v, owned);
    return result;
}

// Closure hívása: a függvénymutató a fejléc után áll, első argumentuma maga a closure.
string Codegen::call_closure(const string& closure, const vector<string>& args, const Ty& ret) {
    string fp_addr = emit_tmp(cat("getelementptr inbounds i8, ptr ", closure, ", i64 ", HEADER));
    string fp = emit_tmp("load ptr, ptr " + fp_addr);
    string call = cat("call ", llvm_type(ret), " ", fp, "(", join(args, ", "), ")");
    if (ret.k == TyK::Void) { emit(call); return ""; }
    return emit_tmp(call);
}

// `par_map` / `par_filter` / `par_reduce`.
string Codegen::par_op(ListOp op, const TExpr& list, const TExpr& func, const TExpr* init, const Ty& result_ty) {
    Ty elem = list.ty.a[0];
    size_t index = par_db++;
    // lambdánál közvetlen hívás (a törzse a ciklusba olvasztható), különben a closure mutatója
    optional<string> kozvetlen;
    if (func.kind == XK::Closure) kozvetlen = symbol(func.s);
    optional<std::pair<string, Ty>> init_v;
    if (init) { string v = expr(*init); init_v = {v, init->ty}; }
    auto [l, l_owned] = expr_borrowed(list);
    auto [f, f_owned] = expr_borrowed(func);
    const string* koz = kozvetlen ? &*kozvetlen : nullptr;
    string result;
    switch (op) {
        case ListOp::ParMap: {
            const Ty& out = result_ty.a[0];
            thunks.push_back(par_ciklus(index, op, elem, out, koz));
            string desc = list_type_desc(program, out);
            result = emit_tmp(cat("call ptr @aur_par_map(ptr ", l, ", ptr ", f, ", ptr @\"aur.par.", index, "\", ptr ", desc, ")"));
            break;
        }
        case ListOp::ParFilter:
            thunks.push_back(par_ciklus(index, op, elem, Ty::Bool(), koz));
            result = emit_tmp(cat("call ptr @aur_par_filter(ptr ", l, ", ptr ", f, ", ptr @\"aur.par.", index, "\")"));
            break;
        case ListOp::ParReduce: {
            thunks.push_back(par_ciklus(index, op, elem, elem, koz));
            string b = to_bits(init_v->first, init_v->second);
            string r = emit_tmp(cat("call i64 @aur_par_reduce(ptr ", l, ", ptr ", f, ", ptr @\"aur.par.", index, "\", ptr @\"aur.par.comb.", index, "\", i64 ", b, ")"));
            result = from_bits(r, elem);
            break;
        }
        default: abort();
    }
    drop_temp(l, l_owned);
    drop_temp(f, f_owned);
    return result;
}

// `each` / `map` / `filter` / `reduce`: ciklus a lista elemein, a függvényérték hívásával.
string Codegen::list_op(ListOp op, const TExpr& list, const TExpr& func, const TExpr* init, const Ty& result_ty) {
    Ty elem = list.ty.a[0];
    Ty fn_ret = func.ty.ret();

    optional<string> acc_slot;
    if (init) {
        string v = expr(*init);
        string slot = tmp();  // egyedi név a veremhelynek
        extra_allocas += cat("  ", slot, " = alloca ", llvm_type(init->ty), "\n");
        emit(cat("store ", llvm_type(init->ty), " ", v, ", ptr ", slot));
        acc_slot = slot;
    }
    auto [l, l_owned] = expr_borrowed(list);
    auto [f, f_owned] = expr_borrowed(func);
    optional<string> result;
    if (op == ListOp::Map || op == ListOp::Filter) {
        string desc = list_type_desc(program, result_ty.a[0]);
        result = emit_tmp(cat("call ptr @aur_list_new(ptr ", desc, ", i64 0)"));
    }
    string len_addr = emit_tmp(cat("getelementptr inbounds i8, ptr ", l, ", i64 ", HEADER));
    string len = emit_tmp("load i64, ptr " + len_addr);

    string idx_slot = tmp();
    extra_allocas += cat("  ", idx_slot, " = alloca i64\n");
    emit(cat("store i64 0, ptr ", idx_slot));
    string cond_l = label("loop.cond");
    string body_l = label("loop.body");
    string end_l = label("loop.end");
    terminate("br label %" + cond_l);
    start_block(cond_l);
    string i = emit_tmp("load i64, ptr " + idx_slot);
    string more = emit_tmp(cat("icmp slt i64 ", i, ", ", len));
    terminate(cat("br i1 ", more, ", label %", body_l, ", label %", end_l));
    start_block(body_l);

    // az elem saját referenciaként kerül a hívott függvényhez
    bool inline_elem = lapos_elem(program, elem);
    string x;
    if (elem.k == TyK::Bool) {
        string addr = emit_tmp(cat("call ptr @aur_list_at_b(ptr ", l, ", i64 ", i, ", i64 0)"));
        x = load_bajt(addr);
    } else if (inline_elem) {
        // lapos rekord lista: a hívott saját másolatot kap (lent nincs külön retain)
        x = emit_tmp(cat("call ptr @aur_lista_kimasol(ptr ", l, ", i64 ", i, ", i64 0)"));
    } else {
        string addr = emit_tmp(cat("call ptr @aur_list_at(ptr ", l, ", i64 ", i, ", i64 0)"));
        x = load_slot(addr, elem);
    }
    if (elem.is_ref() && !inline_elem) retain(x);
    string x_arg = llvm_type(elem) + " " + x;
    switch (op) {
        case ListOp::Each: {
            string r = call_closure(f, {"ptr " + f, x_arg}, fn_ret);
            if (fn_ret.is_ref()) release(r);
            break;
        }
        case ListOp::Map: {
            string r = call_closure(f, {"ptr " + f, x_arg}, fn_ret);
            string bits = to_bits(r, fn_ret);
            emit(cat("call void @aur_list_push(ptr ", *result, ", i64 ", bits, ")"));
            break;
        }
        case ListOp::Filter: {
            if (elem.is_ref()) retain(x);  // egy a hívásnak, egy az esetleges megtartásnak
            string keep = call_closure(f, {"ptr " + f, x_arg}, Ty::Bool());
            string keep_l = label("filter.keep");
            string skip_l = label("filter.skip");
            string next_l = label("filter.next");
            terminate(cat("br i1 ", keep, ", label %", keep_l, ", label %", skip_l));
            start_block(keep_l);
            string bits = to_bits(x, elem);
            emit(cat("call void @aur_list_push(ptr ", *result, ", i64 ", bits, ")"));
            terminate("br label %" + next_l);
            start_block(skip_l);
            if (elem.is_ref()) release(x);
            terminate("br label %" + next_l);
            start_block(next_l);
            break;
        }
        case ListOp::Reduce: {
            string acc_ty = llvm_type(result_ty);
            string a = emit_tmp(cat("load ", acc_ty, ", ptr ", *acc_slot));
            string r = call_closure(f, {"ptr " + f, cat(acc_ty, " ", a), x_arg}, result_ty);
            emit(cat("store ", acc_ty, " ", r, ", ptr ", *acc_slot));
            break;
        }
        default: abort();
    }
    string next = emit_tmp(cat("add i64 ", i, ", 1"));
    emit(cat("store i64 ", next, ", ptr ", idx_slot));
    terminate("br label %" + cond_l);
    start_block(end_l);

    drop_temp(l, l_owned);
    drop_temp(f, f_owned);
    switch (op) {
        case ListOp::Each: return "";
        case ListOp::Map: case ListOp::Filter: return *result;
        case ListOp::Reduce: return emit_tmp(cat("load ", llvm_type(result_ty), ", ptr ", *acc_slot));
        default: abort();
    }
}

// `string(x)` – a futtatókörnyezet formázza.
string Codegen::to_string(const TExpr& inner) {
    const Ty& t = inner.ty;
    if (t.k == TyK::Fixed && !t.fix.is_signed && t.fix.bits == 64) {
        string v = expr(inner);
        return emit_tmp(cat("call ptr @aur_str_from_u64(i64 ", v, ")"));
    }
    switch (t.k) {
        case TyK::F32: { string v = expr(inner); return emit_tmp(cat("call ptr @aur_str_from_f32(double ", v, ")")); }
        case TyK::Mutato: { string v = expr(inner); return emit_tmp(cat("call ptr @aur_str_from_mutato(ptr ", v, ")")); }
        case TyK::Int: case TyK::Fixed: { string v = expr(inner); return emit_tmp(cat("call ptr @aur_str_from_int(i64 ", v, ")")); }
        case TyK::Float: { string v = expr(inner); return emit_tmp(cat("call ptr @aur_str_from_float(double ", v, ")")); }
        case TyK::Bool: {
            string v = expr(inner);
            string w = emit_tmp(cat("zext i1 ", v, " to i64"));
            return emit_tmp(cat("call ptr @aur_str_from_bool(i64 ", w, ")"));
        }
        default: {
            auto [v, owned] = expr_borrowed(inner);
            string s = emit_tmp(cat("call ptr @aur_str_from_obj(ptr ", v, ")"));
            drop_temp(v, owned);
            return s;
        }
    }
}

// C-függvény hívása a C ABI szerint.
string Codegen::kulso_hivas(const string& nev, const vector<TExpr>& args, const Ty& ret) {
    auto c_tipus = [](const Ty& t, bool eredmeny) -> string {
        switch (t.k) {
            case TyK::Fixed:
                if (t.fix.bits < 32) {
                    const char* attr = t.fix.is_signed ? "signext" : "zeroext";
                    return eredmeny ? cat(attr, " ", t.fix.ll()) : cat(t.fix.ll(), " ", attr);
                }
                return t.fix.ll();
            case TyK::Int: return "i64";
            case TyK::F32: return "float";
            case TyK::Float: return "double";
            case TyK::Bool: return eredmeny ? "zeroext i1" : "i1 zeroext";
            case TyK::Void: return "void";
            default: return "ptr";
        }
    };
    vector<string> lista, decl;
    vector<std::pair<string, bool>> ideiglenes;
    for (auto& a : args) {
        auto [v, owned] = expr_borrowed(a);
        ideiglenes.emplace_back(v, owned);
        string ct = c_tipus(a.ty, false);
        string ertek;
        if (a.ty.k == TyK::Fixed && a.ty.fix.bits < 64) ertek = emit_tmp(cat("trunc i64 ", v, " to ", a.ty.fix.ll()));
        else if (a.ty.k == TyK::F32) ertek = emit_tmp(cat("fptrunc double ", v, " to float"));
        // aur_str: fejléc, hossz, majd az adat (NUL-lal zárva)
        else if (a.ty.k == TyK::Str) ertek = emit_tmp(cat("getelementptr inbounds i8, ptr ", v, ", i64 ", HEADER + 8));
        // aur_bajtok: fejléc, hossz, kapacitás, adatmutató
        else if (a.ty.k == TyK::Bajtok) {
            string hely = emit_tmp(cat("getelementptr inbounds i8, ptr ", v, ", i64 ", HEADER + 16));
            ertek = emit_tmp("load ptr, ptr " + hely);
        } else ertek = v;
        lista.push_back(ct + " " + ertek);
        decl.push_back(ct);
    }
    string ret_c = c_tipus(ret, true);
    string key = "kulso:" + nev;
    if (!rt_decls.count(key)) rt_decls[key] = cat("declare ", ret_c, " @", nev, "(", join(decl, ", "), ")");
    string hivas = cat("call ", ret_c, " @", nev, "(", join(lista, ", "), ")");
    string eredmeny;
    if (ret.k == TyK::Void) emit(hivas);
    else {
        string r = emit_tmp(hivas);
        if (ret.k == TyK::Fixed && ret.fix.bits < 64) {
            const char* ext = ret.fix.is_signed ? "sext" : "zext";
            eredmeny = emit_tmp(cat(ext, " ", ret.fix.ll(), " ", r, " to i64"));
        } else if (ret.k == TyK::F32) eredmeny = emit_tmp(cat("fpext float ", r, " to double"));
        else eredmeny = r;
    }
    for (auto& [v, owned] : ideiglenes) drop_temp(v, owned);
    return eredmeny;
}

// Hibaág: ha `feltetel` igaz, a `hivas` (egy noreturn futtatókörnyezeti hívás) fut.
void Codegen::hibaag(const string& feltetel, const string& hivas) {
    string fail_l = label("fix.hiba");
    string ok_l = label("fix.ok");
    terminate(cat("br i1 ", feltetel, ", label %", fail_l, ", label %", ok_l));
    start_block(fail_l);
    emit(hivas);
    terminate("unreachable");
    start_block(ok_l);
}

string Codegen::fix_kiterjeszt(FixInt f, const string& v) {
    if (f.bits == 64) return v;
    const char* op = f.is_signed ? "sext" : "zext";
    return emit_tmp(cat(op, " ", f.ll(), " ", v, " to i64"));
}

string Codegen::fix_szukit(FixInt f, const string& v) {
    if (f.bits == 64) return v;
    return emit_tmp(cat("trunc i64 ", v, " to ", f.ll()));
}

// Fix szélességű egészek művelete.
string Codegen::fix_binary(BinOp op, FixInt f, const string& l, const string& r, size_t line) {
    auto pred = [&](BinOp o) -> const char* {
        switch (o) {
            case BinOp::Eq: return "eq";
            case BinOp::Ne: return "ne";
            case BinOp::Lt: return f.is_signed ? "slt" : "ult";
            case BinOp::Le: return f.is_signed ? "sle" : "ule";
            case BinOp::Gt: return f.is_signed ? "sgt" : "ugt";
            case BinOp::Ge: return f.is_signed ? "sge" : "uge";
            default: abort();
        }
    };
    if (op == BinOp::Eq || op == BinOp::Ne || op == BinOp::Lt || op == BinOp::Le || op == BinOp::Gt || op == BinOp::Ge) {
        // a tárolt alak normalizált, így a 64 bites összehasonlítás helyes
        return emit_tmp(cat("icmp ", pred(op), " i64 ", l, ", ", r));
    }
    string t = f.ll();
    string a = fix_szukit(f, l);
    string b = fix_szukit(f, r);
    string tulcsordulas = cat("call void @aur_tulcsordulas(i64 ", line, ", i64 ", f.kod(), ")");
    string eredmeny;
    switch (op) {
        case BinOp::Add: case BinOp::Sub: case BinOp::Mul: {
            const char* muvelet = op == BinOp::Add ? "add" : op == BinOp::Sub ? "sub" : "mul";
            string intr = cat("llvm.", f.is_signed ? "s" : "u", muvelet, ".with.overflow.", t);
            if (!rt_decls.count(intr)) rt_decls[intr] = cat("declare {", t, ", i1} @", intr, "(", t, ", ", t, ")");
            string par = emit_tmp(cat("call {", t, ", i1} @", intr, "(", t, " ", a, ", ", t, " ", b, ")"));
            string v = emit_tmp(cat("extractvalue {", t, ", i1} ", par, ", 0"));
            string o = emit_tmp(cat("extractvalue {", t, ", i1} ", par, ", 1"));
            hibaag(o, tulcsordulas);
            eredmeny = v;
            break;
        }
        case BinOp::WrapAdd: eredmeny = emit_tmp(cat("add ", t, " ", a, ", ", b)); break;
        case BinOp::WrapSub: eredmeny = emit_tmp(cat("sub ", t, " ", a, ", ", b)); break;
        case BinOp::WrapMul: eredmeny = emit_tmp(cat("mul ", t, " ", a, ", ", b)); break;
        case BinOp::Div: case BinOp::Mod: {
            string nulla = emit_tmp(cat("icmp eq ", t, " ", b, ", 0"));
            hibaag(nulla, cat("call void @aur_div_fail(i64 0, i64 ", line, ")"));
            string oszto = b;
            if (f.is_signed) {
                // MIN / -1 túlcsordul; MIN % -1 = 0 (az LLVM-ben nem definiált, ezért kikerüljük)
                __int128 min = -((__int128)1 << (f.bits - 1));
                string m1 = emit_tmp(cat("icmp eq ", t, " ", b, ", -1"));
                string am = emit_tmp(cat("icmp eq ", t, " ", a, ", ", min));
                string rossz = emit_tmp(cat("and i1 ", m1, ", ", am));
                if (op == BinOp::Div) hibaag(rossz, tulcsordulas);
                else oszto = emit_tmp(cat("select i1 ", rossz, ", ", t, " 1, ", t, " ", b));
            }
            const char* instr = op == BinOp::Div ? (f.is_signed ? "sdiv" : "udiv") : (f.is_signed ? "srem" : "urem");
            eredmeny = emit_tmp(cat(instr, " ", t, " ", a, ", ", oszto));
            break;
        }
        default: abort();
    }
    return fix_kiterjeszt(f, eredmeny);
}

// double → f32 pontosság (kerekítés), vissza double-ként.
string Codegen::f32_kerekit(const string& v) {
    string f = emit_tmp(cat("fptrunc double ", v, " to float"));
    return emit_tmp(cat("fpext float ", f, " to double"));
}

string Codegen::f32_binary(BinOp op, const string& l, const string& r) {
    string r_ = binary(op, Ty::Float(), l, r);
    if (op == BinOp::Add || op == BinOp::Sub || op == BinOp::Mul || op == BinOp::Div || op == BinOp::Mod) return f32_kerekit(r_);
    return r_;
}

// Átváltás számtípusok között, a céltípus tartományának ellenőrzésével.
string Codegen::atvalt(const string& v, const Ty& honnan, const Ty& hova, size_t line) {
    auto egesz = [](const Ty& t) { return t.k == TyK::Int || t.k == TyK::Fixed; };
    auto u64_ = [](const Ty& t) { return t.k == TyK::Fixed && !t.fix.is_signed && t.fix.bits == 64; };
    auto elojeles = [](const Ty& t) { return t.k == TyK::Int || (t.k == TyK::Fixed && t.fix.is_signed); };
    int64_t cel_kod = hova.k == TyK::Fixed ? hova.fix.kod() : 0;
    if (egesz(honnan) && egesz(hova)) {
        string hivas = cat("call void @aur_atvaltas_hiba(i64 ", line, ", i64 ", v, ", i64 ", (int64_t)u64_(honnan), ", i64 ", cel_kod, ")");
        if (hova.k == TyK::Int) {
            if (u64_(honnan)) { string rossz = emit_tmp(cat("icmp slt i64 ", v, ", 0")); hibaag(rossz, hivas); }
        } else if (hova.fix.bits == 64) {
            // u64: a forrás negatív értéke nem fér el
            if (elojeles(honnan)) { string rossz = emit_tmp(cat("icmp slt i64 ", v, ", 0")); hibaag(rossz, hivas); }
        } else {
            int64_t mn = (int64_t)hova.fix.min(), mx = (int64_t)hova.fix.max();
            string rossz;
            if (u64_(honnan)) rossz = emit_tmp(cat("icmp ugt i64 ", v, ", ", mx));
            else {
                string kicsi = emit_tmp(cat("icmp slt i64 ", v, ", ", mn));
                string nagy = emit_tmp(cat("icmp sgt i64 ", v, ", ", mx));
                rossz = emit_tmp(cat("or i1 ", kicsi, ", ", nagy));
            }
            hibaag(rossz, hivas);
        }
        return v;
    }
    if (!egesz(honnan) && egesz(hova)) {
        // lebegőpontosból egészbe: nulla felé csonkít; NaN és tartományon kívül: hiba
        double also, felso;
        if (hova.k == TyK::Int) { also = -9223372036854775808.0; felso = 9223372036854775808.0; }
        else { also = (double)(hova.fix.min() - 1); felso = (double)(hova.fix.max() + 1); }
        const char* also_op = hova.k == TyK::Int ? "oge" : "ogt";
        string a = emit_tmp(cat("fcmp ", also_op, " double ", v, ", ", float_literal(also)));
        string f_ = emit_tmp(cat("fcmp olt double ", v, ", ", float_literal(felso)));
        string jo = emit_tmp(cat("and i1 ", a, ", ", f_));
        string rossz = emit_tmp(cat("xor i1 ", jo, ", true"));
        hibaag(rossz, cat("call void @aur_atvaltas_hiba_float(i64 ", line, ", double ", v, ", i64 ", cel_kod, ")"));
        const char* instr = u64_(hova) ? "fptoui" : "fptosi";
        return emit_tmp(cat(instr, " double ", v, " to i64"));
    }
    if (egesz(honnan)) {
        const char* instr = u64_(honnan) ? "uitofp" : "sitofp";
        string d = emit_tmp(cat(instr, " i64 ", v, " to double"));
        if (hova.k == TyK::F32) return f32_kerekit(d);
        return d;
    }
    if (hova.k == TyK::F32) return f32_kerekit(v);
    return v;  // f32 → float: a tárolt double maga az érték
}

// Egész osztás / maradék előtt: nulla osztó és az `int` legkisebb értékének -1-gyel osztása futásidejű hiba.
void Codegen::int_div_check(const string& l, const string& r, size_t line) {
    {   // ismert, ártalmatlan osztó (a Rust `parse::<i64>()` szigorú: csak [+-]számjegyek)
        char* end = nullptr;
        if (!r.empty() && (isdigit((unsigned char)r[0]) || ((r[0] == '-' || r[0] == '+') && r.size() > 1))) {
            errno = 0;
            long long val = strtoll(r.c_str(), &end, 10);
            if (errno == 0 && *end == 0 && val != 0 && val != -1) return;
        }
    }
    string zero = emit_tmp(cat("icmp eq i64 ", r, ", 0"));
    string minus = emit_tmp(cat("icmp eq i64 ", r, ", -1"));
    string min = emit_tmp(cat("icmp eq i64 ", l, ", ", INT64_MIN));
    string over = emit_tmp(cat("and i1 ", minus, ", ", min));
    string bad = emit_tmp(cat("or i1 ", zero, ", ", over));
    string fail_l = label("div.hiba");
    string ok_l = label("div.ok");
    terminate(cat("br i1 ", bad, ", label %", fail_l, ", label %", ok_l));
    start_block(fail_l);
    emit(cat("call void @aur_div_fail(i64 ", r, ", i64 ", line, ")"));
    terminate("unreachable");
    start_block(ok_l);
}

string Codegen::binary(BinOp op, const Ty& ty, const string& l, const string& r) {
    switch (ty.k) {
        case TyK::Int: {
            const char* instr;
            switch (op) {
                case BinOp::Add: case BinOp::WrapAdd: instr = "add"; break;
                case BinOp::Sub: case BinOp::WrapSub: instr = "sub"; break;
                case BinOp::Mul: case BinOp::WrapMul: instr = "mul"; break;
                case BinOp::Div: instr = "sdiv"; break;
                case BinOp::Mod: instr = "srem"; break;
                default: return emit_tmp(cat("icmp ", int_predicate(op), " i64 ", l, ", ", r));
            }
            return emit_tmp(cat(instr, " i64 ", l, ", ", r));
        }
        case TyK::Float: {
            const char* instr;
            switch (op) {
                case BinOp::Add: instr = "fadd"; break;
                case BinOp::Sub: instr = "fsub"; break;
                case BinOp::Mul: instr = "fmul"; break;
                case BinOp::Div: instr = "fdiv"; break;
                case BinOp::Mod: instr = "frem"; break;
                default: {
                    const char* pred;
                    switch (op) {
                        case BinOp::Eq: pred = "oeq"; break;
                        case BinOp::Ne: pred = "une"; break;
                        case BinOp::Lt: pred = "olt"; break;
                        case BinOp::Le: pred = "ole"; break;
                        case BinOp::Gt: pred = "ogt"; break;
                        case BinOp::Ge: pred = "oge"; break;
                        default: abort();
                    }
                    return emit_tmp(cat("fcmp ", pred, " double ", l, ", ", r));
                }
            }
            return emit_tmp(cat(instr, " double ", l, ", ", r));
        }
        case TyK::Bool: return emit_tmp(cat("icmp ", int_predicate(op), " i1 ", l, ", ", r));
        case TyK::Mutato: return emit_tmp(cat("icmp ", int_predicate(op), " ptr ", l, ", ", r));
        default: fprintf(stderr, "nem primitív típus\n"); abort();
    }
}

// Rövidzáras `and` / `or`: a jobb oldal csak szükség esetén értékelődik ki.
string Codegen::logical(BinOp op, const TExpr& l, const TExpr& r) {
    string lv = expr(l);
    string from_l = current_label;
    string rhs_l = label("logic.rhs");
    string end_l = label("logic.end");
    const char* short_val;
    string br;
    if (op == BinOp::And) { short_val = "false"; br = cat("br i1 ", lv, ", label %", rhs_l, ", label %", end_l); }
    else { short_val = "true"; br = cat("br i1 ", lv, ", label %", end_l, ", label %", rhs_l); }
    terminate(br);
    start_block(rhs_l);
    string rv = expr(r);
    string from_r = current_label;
    terminate("br label %" + end_l);
    start_block(end_l);
    return emit_tmp(cat("phi i1 [ ", short_val, ", %", from_l, " ], [ ", rv, ", %", from_r, " ]"));
}
