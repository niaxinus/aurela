// Kódgenerátor, 2. rész: kifejezések.
#include "codegen_int.hpp"

static string join(const vector<string>& v, const string& sep) {
    string r;
    for (size_t i = 0; i < v.size(); i++) { if (i) r += sep; r += v[i]; }
    return r;
}

// Kiértékeli a kifejezést, és visszaadja az IR-operandust. Referencia típusnál az eredmény saját (+1)
// referencia. `semmi` típusú kifejezésnél üres szöveg.
string Codegen::expr(const TExpr& e) {
    switch (e.kind) {
        case XK::Bpf: fprintf(stderr, "BPF-művelet natív kódban\n"); abort();
        case XK::Int: return std::to_string(e.i);
        case XK::Float: return float_literal(e.f);
        case XK::Bool: return e.b ? "true" : "false";
        // halhatatlan statikus objektumok: nem kell retain
        case XK::Str: return static_object(ConstVal::Str(e.s));
        case XK::Static: return static_object(*e.cv);
        case XK::Local: {
            string slot = slots[e.id];
            string v = emit_tmp(cat("load ", llvm_type(e.ty), ", ptr ", slot));
            if (e.ty.is_ref()) retain(v);
            return v;
        }
        case XK::Global: {
            string sym = symbol(program.globals[e.id].symbol);
            string v = emit_tmp(cat("load ", llvm_type(e.ty), ", ptr ", sym));
            if (e.ty.is_ref()) retain(v);
            return v;
        }
        case XK::Unary: {
            const TExpr& inner = *e.x;
            string v = expr(inner);
            if (e.unop == UnOp::Neg) {
                if (inner.ty.k == TyK::Float || inner.ty.k == TyK::F32) return emit_tmp("fneg double " + v);
                if (inner.ty.k == TyK::Fixed) {
                    // csak előjeles típus negálható; -MIN nem fér el a típusban
                    FixInt f = inner.ty.fix;
                    string r = emit_tmp(cat("sub i64 0, ", v));
                    string nagy = emit_tmp(cat("icmp sgt i64 ", r, ", ", f.max()));
                    string hivas = cat("call void @aur_tulcsordulas(i64 ", sor, ", i64 ", f.kod(), ")");
                    hibaag(nagy, hivas);
                    return r;
                }
                return emit_tmp(cat("sub i64 0, ", v));
            }
            return emit_tmp(cat("xor i1 ", v, ", true"));
        }
        case XK::Binary: {
            const TExpr& l = *e.x;
            const TExpr& r = *e.y;
            BinOp op = e.binop;
            if (op == BinOp::And || op == BinOp::Or) return logical(op, l, r);
            if (l.ty.is_ref()) {
                auto [lv, lo] = expr_borrowed(l);
                auto [rv, ro] = expr_borrowed(r);
                string result;
                switch (op) {
                    case BinOp::Add:
                        if (l.ty.k == TyK::Bajtok) result = emit_tmp(cat("call ptr @aur_bajtok_concat(ptr ", lv, ", ptr ", rv, ")"));
                        else result = emit_tmp(cat("call ptr @aur_str_concat(ptr ", lv, ", ptr ", rv, ")"));
                        break;
                    case BinOp::Lt: case BinOp::Le: case BinOp::Gt: case BinOp::Ge: {
                        string c = emit_tmp(cat("call i64 @aur_str_cmp(ptr ", lv, ", ptr ", rv, ")"));
                        result = emit_tmp(cat("icmp ", int_predicate(op), " i64 ", c, ", 0"));
                        break;
                    }
                    case BinOp::Eq: case BinOp::Ne: {
                        string eq = emit_tmp(cat("call i64 @aur_eq(ptr ", lv, ", ptr ", rv, ")"));
                        const char* pred = op == BinOp::Eq ? "ne" : "eq";
                        result = emit_tmp(cat("icmp ", pred, " i64 ", eq, ", 0"));
                        break;
                    }
                    default: fprintf(stderr, "művelet referencia típuson\n"); abort();
                }
                drop_temp(lv, lo);
                drop_temp(rv, ro);
                return result;
            }
            string lv = expr(l);
            string rv = expr(r);
            if (l.ty.k == TyK::Fixed) return fix_binary(op, l.ty.fix, lv, rv, e.line);
            if (l.ty.k == TyK::F32) return f32_binary(op, lv, rv);
            if (l.ty.k == TyK::Int && (op == BinOp::Div || op == BinOp::Mod)) int_div_check(lv, rv, e.line);
            return binary(op, l.ty, lv, rv);
        }
        case XK::KulsoHivas: return kulso_hivas(e.s, e.args, e.ty);
        case XK::Atvalt: {
            string v = expr(*e.x);
            return atvalt(v, e.x->ty, e.ty, e.line);
        }
        case XK::Cast: {
            if (e.ty.k == TyK::Str) return to_string(*e.x);
            string v = expr(*e.x);
            const Ty& from = e.x->ty;
            string instr;
            if (from.k == TyK::Float && e.ty.k == TyK::Int) instr = cat("fptosi double ", v, " to i64");
            else if (from.k == TyK::Int && e.ty.k == TyK::Float) instr = cat("sitofp i64 ", v, " to double");
            else if (from.k == TyK::Bool && e.ty.k == TyK::Int) instr = cat("zext i1 ", v, " to i64");
            else { fprintf(stderr, "nem támogatott konverzió\n"); abort(); }
            return emit_tmp(instr);
        }
        case XK::Call: {
            vector<string> list;
            for (auto& a : e.args) { string v = expr(a); list.push_back(llvm_type(a.ty) + " " + v); }
            string call = cat("call ", llvm_type(e.ty), " ", symbol(e.s), "(", join(list, ", "), ")");
            if (e.ty.k == TyK::Void) { emit(call); return ""; }
            return emit_tmp(call);
        }
        case XK::Print: {
            const TExpr& inner = *e.x;
            if (inner.ty.k == TyK::Fixed && !inner.ty.fix.is_signed && inner.ty.fix.bits == 64) {
                string v = expr(inner); emit(cat("call void @aur_print_u64(i64 ", v, ")"));
            } else if (inner.ty.k == TyK::Int || inner.ty.k == TyK::Fixed) {
                string v = expr(inner); emit(cat("call void @aur_print_int(i64 ", v, ")"));
            } else if (inner.ty.k == TyK::F32) {
                string v = expr(inner); emit(cat("call void @aur_print_f32(double ", v, ")"));
            } else if (inner.ty.k == TyK::Mutato) {
                string v = expr(inner); emit(cat("call void @aur_print_mutato(ptr ", v, ")"));
            } else if (inner.ty.k == TyK::Float) {
                string v = expr(inner); emit(cat("call void @aur_print_float(double ", v, ")"));
            } else if (inner.ty.k == TyK::Bool) {
                string v = expr(inner);
                string w = emit_tmp(cat("zext i1 ", v, " to i64"));
                emit(cat("call void @aur_print_bool(i64 ", w, ")"));
            } else {
                auto [v, owned] = expr_borrowed(inner);
                emit(cat("call void @aur_print_obj(ptr ", v, ")"));
                drop_temp(v, owned);
            }
            return "";
        }
        case XK::Tuple: {
            vector<Ty> tys;
            for (auto& t : e.args) tys.push_back(t.ty);
            string desc = ennes_leiro(tys);
            string obj = emit_tmp(cat("call ptr @aur_alloc(ptr ", desc, ", i64 ", HEADER + 8 * e.args.size(), ")"));
            for (size_t i = 0; i < e.args.size(); i++) {
                string v = expr(e.args[i]);
                string addr = field_addr(obj, i);
                store_slot(addr, v, e.args[i].ty);
            }
            return obj;
        }
        case XK::Record: {
            size_t size = HEADER + 8 * e.args.size();
            string desc = type_desc(program.records[e.id].symbol);
            string obj = emit_tmp(cat("call ptr @aur_alloc(ptr ", desc, ", i64 ", size, ")"));
            for (size_t i = 0; i < e.args.size(); i++) {
                string v = expr(e.args[i]);
                string addr = field_addr(obj, i);
                store_slot(addr, v, e.args[i].ty);
            }
            return obj;
        }
        case XK::List: {
            const Ty& elem = e.ty.a[0];
            if (e.args.empty()) {
                // üres lista: statikus, halhatatlan objektum (az első push-nál a COW másol)
                return static_object(ConstVal::List(elem, {}));
            }
            string list = emit_tmp(cat("call ptr @aur_list_new(ptr ", list_type_desc(program, elem), ", i64 ", e.args.size(), ")"));
            for (auto& item : e.args) {
                string v = expr(item);
                string bits = to_bits(v, elem);
                emit(cat("call void @aur_list_push(ptr ", list, ", i64 ", bits, ")"));
            }
            return list;
        }
        case XK::Map: {
            const Ty& kt = e.ty.a[0];
            const Ty& vt = e.ty.a[1];
            if (e.pairs.empty()) {
                // üres szótár: statikus, halhatatlan objektum (az első íráskor a COW másol)
                return static_object(ConstVal::EmptyMap(kt, vt));
            }
            string desc = map_type_desc(kt, vt);
            string map = emit_tmp(cat("call ptr @aur_map_new(ptr ", desc, ")"));
            for (auto& [k, v] : e.pairs) {
                auto [kv, ko] = expr_borrowed(k);
                string kb = to_bits(kv, k.ty);
                string vv = expr(v);
                string vb = to_bits(vv, v.ty);
                string addr = emit_tmp(cat("call ptr @aur_map_slot(ptr ", map, ", i64 ", kb, ", i64 1, i64 0)"));
                // ismétlődő kulcsnál a korábbi érték elengedése
                string old = emit_tmp(cat("load i64, ptr ", addr));
                emit(cat("store i64 ", vb, ", ptr ", addr));
                if (v.ty.is_ref()) {
                    string p = emit_tmp(cat("inttoptr i64 ", old, " to ptr"));
                    release(p);
                }
                drop_temp(kv, ko);
            }
            return map;
        }
        case XK::MapGet: {
            auto [m, mo] = expr_borrowed(*e.x);
            auto [k, ko] = expr_borrowed(*e.y);
            string kb = to_bits(k, e.y->ty);
            string addr = emit_tmp(cat("call ptr @aur_map_slot(ptr ", m, ", i64 ", kb, ", i64 0, i64 ", e.line, ")"));
            string v = load_slot(addr, e.ty);
            if (e.ty.is_ref()) retain(v);
            drop_temp(k, ko);
            drop_temp(m, mo);
            return v;
        }
        case XK::Field: {
            // `ps[i].x` lapos rekord listán: a mező közvetlenül a lista adatából
            const TExpr& base = *e.x;
            string b; bool owned;
            if (base.kind == XK::Index && inline_lista(program, base.x->ty)) {
                const TExpr& lista = *base.x;
                auto [l, l_owned] = expr_borrowed(lista);
                string i = expr(*base.y);
                string elem = inline_elem_cim(l, lista.ty, i, base.line);
                if (l_owned) {
                    // ideiglenes lista: a mezőt előbb ki kell olvasni, utána engedhető el
                    string addr = field_addr(elem, e.id);
                    string v = load_slot(addr, e.ty);
                    release(l);
                    return v;
                }
                b = elem; owned = false;
            } else {
                auto p = expr_borrowed(base);
                b = p.first; owned = p.second;
            }
            string addr = field_addr(b, e.id);
            string v = load_slot(addr, e.ty);
            if (e.ty.is_ref()) retain(v);
            drop_temp(b, owned);
            return v;
        }
        case XK::Index: {
            const TExpr& base = *e.x;
            // lapos rekord lista: az elem értékként saját másolat
            if (inline_lista(program, base.ty)) {
                auto [b, owned] = expr_borrowed(base);
                string i = expr(*e.y);
                string elem = inline_elem_cim(b, base.ty, i, e.line);
                string v = emit_tmp(cat("call ptr @aur_rekord_masolat(ptr ", elem, ")"));
                drop_temp(b, owned);
                return v;
            }
            if (base.ty.k == TyK::List && base.ty.a[0].k == TyK::Bool) {
                // bool lista: elemenként egy bájt
                auto [b, owned] = expr_borrowed(base);
                string i = expr(*e.y);
                string addr = emit_tmp(cat("call ptr @aur_list_at_b(ptr ", b, ", i64 ", i, ", i64 ", e.line, ")"));
                string v = load_bajt(addr);
                drop_temp(b, owned);
                return v;
            }
            auto [b, owned] = expr_borrowed(base);
            string i = expr(*e.y);
            string addr = emit_tmp(cat("call ptr @aur_list_at(ptr ", b, ", i64 ", i, ", i64 ", e.line, ")"));
            string v = load_slot(addr, e.ty);
            if (e.ty.is_ref()) retain(v);
            drop_temp(b, owned);
            return v;
        }
        case XK::Len: {
            const TExpr& inner = *e.x;
            if (inner.ty.k == TyK::Str) {
                // a string hossza karakterben (UTF-8)
                auto [b, owned] = expr_borrowed(inner);
                string v = emit_tmp(cat("call i64 @aur_str_chars(ptr ", b, ")"));
                drop_temp(b, owned);
                return v;
            }
            // a lista hossza a fejléc után, a 16. bájttól van
            auto [b, owned] = expr_borrowed(inner);
            string addr = emit_tmp(cat("getelementptr inbounds i8, ptr ", b, ", i64 ", HEADER));
            string v = emit_tmp(cat("load i64, ptr ", addr));
            drop_temp(b, owned);
            return v;
        }
        case XK::Push: {
            string v = expr(*e.x);
            string bits = to_bits(v, e.x->ty);
            string list = place_unique_object(*e.place);
            emit(cat("call void @aur_list_push(ptr ", list, ", i64 ", bits, ")"));
            return "";
        }
        case XK::Pop: {
            string list = place_unique_object(*e.place);
            string bits = emit_tmp(cat("call i64 @aur_list_pop(ptr ", list, ", i64 ", e.line, ")"));
            return from_bits(bits, e.ty);
        }
        // halhatatlan statikus objektum: nem kell retain
        case XK::FnRef: return fn_object(e.s);
        case XK::Closure: {
            if (e.args.empty()) return closure0_object(symbol(e.s));
            string desc = closure_type_desc(e.s, e.args);
            size_t size = HEADER + 8 + 8 * e.args.size();
            string obj = emit_tmp(cat("call ptr @aur_alloc(ptr ", desc, ", i64 ", size, ")"));
            string fp = emit_tmp(cat("getelementptr inbounds i8, ptr ", obj, ", i64 ", HEADER));
            emit(cat("store ptr ", symbol(e.s), ", ptr ", fp));
            for (size_t k = 0; k < e.args.size(); k++) {
                string v = expr(e.args[k]);
                string addr = emit_tmp(cat("getelementptr inbounds i8, ptr ", obj, ", i64 ", HEADER + 8 + 8 * k));
                store_slot(addr, v, e.args[k].ty);
            }
            return obj;
        }
        case XK::CallValue: {
            auto [c, owned] = expr_borrowed(*e.x);
            vector<string> list{"ptr " + c};
            for (auto& a : e.args) { string v = expr(a); list.push_back(llvm_type(a.ty) + " " + v); }
            string result = call_closure(c, list, e.ty);
            drop_temp(c, owned);
            return result;
        }
        case XK::ListOp: {
            const TExpr* init = e.z ? &*e.z : nullptr;
            if (listop_parhuzamos(e.listop)) return par_op(e.listop, *e.x, *e.y, init, e.ty);
            return list_op(e.listop, *e.x, *e.y, init, e.ty);
        }
        case XK::RtCall: return rt_call(e.s, e.args, e.bits, e.ty);
        case XK::Bit: {
            vector<string> vals;
            for (auto& a : e.args) vals.push_back(expr(a));
            string out;
            string result = bitop_emit(e.bitop, vals, [&]() { return tmp(); }, out);
            body += out;
            return result;
        }
        case XK::Gpu: {
            size_t hivas_sor = e.site.second.line;
            const TExpr& list = *e.x;
            const TExpr& func = *e.y;
            const TExpr* init = e.z ? &*e.z : nullptr;
            GpuOp op = e.gpuop;
            Ty elem = list.ty.a[0];
            Ty elem2 = (op == GpuOp::Zip && init) ? init->ty.a[0] : elem;
            Ty out = ((op == GpuOp::Map || op == GpuOp::Zip) && e.ty.k == TyK::Task) ? e.ty.a[0].a[0] : elem;
            size_t index = gpu_sites.size();
            thunks.push_back(gpu_cpu_functions(index, op, elem, elem2, out));
            Site site; site.op = op; site.func = kernel_symbol(func); site.elem = elem; site.elem2 = elem2; site.out = out;
            gpu_sites.push_back(std::move(site));
            // a lista és a closure tulajdonjoga a futtatókörnyezetre száll
            string l = expr(list);
            // reduce: a kezdőérték mintája; zip: a második lista (tulajdonjoggal)
            optional<string> init_bits;
            if (init) {
                string v = expr(*init);
                init_bits = op == GpuOp::Zip ? v : to_bits(v, init->ty);
            }
            string f = expr(func);
            string site_n = cat("@\"aur.gpu.site.", index, "\"");
            switch (op) {
                case GpuOp::Map:
                    return emit_tmp(cat("call ptr @aur_gpu_map(ptr ", site_n, ", ptr ", l, ", ptr ", f, ", ptr ", list_type_desc(program, out), ")"));
                case GpuOp::Zip:
                    return emit_tmp(cat("call ptr @aur_gpu_zip(ptr ", site_n, ", ptr ", l, ", ptr ", *init_bits, ", ptr ", f, ", ptr ", list_type_desc(program, out), ", i64 ", hivas_sor, ")"));
                case GpuOp::Reduce:
                    return emit_tmp(cat("call ptr @aur_gpu_reduce(ptr ", site_n, ", ptr ", l, ", i64 ", *init_bits, ", ptr ", f, ")"));
            }
            return "";
        }
        case XK::MakeOk: {
            const Ty& inner = e.ty.a[0];
            string bits = "0";
            if (e.x) { string x = expr(*e.x); bits = to_bits(x, e.x->ty); }
            return emit_tmp(cat("call ptr @aur_result_ok(ptr ", result_type_desc(inner), ", i64 ", bits, ")"));
        }
        case XK::MakeErr: {
            const Ty& inner = e.ty.a[0];
            string m = expr(*e.x);
            return emit_tmp(cat("call ptr @aur_result_err(ptr ", result_type_desc(inner), ", ptr ", m, ")"));
        }
        case XK::Try: {
            string r = expr(*e.x);
            string ok = result_is_ok(r);
            string ok_l = label("try.ok");
            string err_l = label("try.err");
            terminate(cat("br i1 ", ok, ", label %", ok_l, ", label %", err_l));
            start_block(err_l);
            if (e.b) {
                emit(cat("call void @aur_result_fail(ptr ", r, ", i64 ", e.line, ")"));
                terminate("unreachable");
            } else {
                // a hibaértéket változatlanul adjuk tovább (a T! elrendezése T-től független)
                release_locals();
                terminate("ret ptr " + r);
            }
            start_block(ok_l);
            return result_take_value(r, e.ty);
        }
        case XK::Else: return else_expr(*e.x, e.err_local, e.handler, e.ty);
        case XK::ListMut: {
            vector<string> vals;
            for (auto& a : e.args) vals.push_back(expr(a));
            const TPlace& place = *e.place;
            switch (e.listmut) {
                case ListMut::Torol: {
                    string list = place_unique_object(place);
                    emit(cat("call void @aur_list_remove(ptr ", list, ", i64 ", vals[0], ", i64 ", e.line, ")"));
                    break;
                }
                case ListMut::MapTorol: {
                    string bits = to_bits(vals[0], e.args[0].ty);
                    string map = place_unique_object(place);
                    emit(cat("call void @aur_map_delete(ptr ", map, ", i64 ", bits, ")"));
                    if (e.args[0].ty.is_ref()) release(vals[0]);
                    break;
                }
                case ListMut::Beszur: {
                    string bits = to_bits(vals[1], e.args[1].ty);
                    string list = place_unique_object(place);
                    emit(cat("call void @aur_list_insert(ptr ", list, ", i64 ", vals[0], ", i64 ", bits, ", i64 ", e.line, ")"));
                    break;
                }
                case ListMut::BajtIr: {
                    string b = place_unique_object(place);
                    emit(cat("call void @aur_bajtok_ir(ptr ", b, ", i64 ", vals[0], ", i64 ", vals[1], ", i64 ", e.line, ")"));
                    break;
                }
                case ListMut::BajtPush: {
                    string b = place_unique_object(place);
                    emit(cat("call void @aur_bajtok_push(ptr ", b, ", i64 ", vals[0], ")"));
                    break;
                }
                case ListMut::BajtPop: {
                    string b = place_unique_object(place);
                    return emit_tmp(cat("call i64 @aur_bajtok_pop(ptr ", b, ", i64 ", e.line, ")"));
                }
                case ListMut::BajtHozzafuz: {
                    string b = place_unique_object(place);
                    emit(cat("call void @aur_bajtok_hozzafuz(ptr ", b, ", ptr ", vals[0], ")"));
                    release(vals[0]);
                    break;
                }
            }
            return "";
        }
        case XK::Spawn: {
            const Ty& ret = e.ty.a[0];
            string task = emit_tmp(cat("call ptr @aur_task_new(ptr @\"aur.taskbody.", escape_name(e.s), "\", i64 ", e.args.size(), ", i64 ", kind(ret), ")"));
            if (e.vedett) emit(cat("call void @aur_task_vedett(ptr ", task, ", i64 ", *e.vedett, ")"));
            for (size_t i = 0; i < e.args.size(); i++) {
                string v = expr(e.args[i]);
                string bits = to_bits(v, e.args[i].ty);
                string slot = emit_tmp(cat("call ptr @aur_task_arg(ptr ", task, ", i64 ", i, ")"));
                emit(cat("store i64 ", bits, ", ptr ", slot));
            }
            if (e.b) {
                // az objektum-argumentumok maszkja: ha a feladat sosem indul el, ezeket kell elengedni
                uint64_t maszk = 0;
                for (size_t i = 0; i < e.args.size(); i++) if (i < 64 && e.args[i].ty.is_ref()) maszk |= (uint64_t)1 << i;
                emit(cat("call void @aur_task_halaszt(ptr ", task, ", i64 ", (int64_t)maszk, ")"));
            } else emit(cat("call void @aur_task_start(ptr ", task, ")"));
            return task;
        }
        case XK::Await: {
            auto [t, owned] = expr_borrowed(*e.x);
            string bits = emit_tmp(cat("call i64 @aur_await(ptr ", t, ")"));
            string v;
            if (e.ty.k != TyK::Void) {
                // a feladat megtartja a saját példányát, a kifejezés saját referenciát kap
                v = from_bits(bits, e.ty);
                if (e.ty.is_ref()) retain(v);
            }
            drop_temp(t, owned);
            return v;
        }
        case XK::Builtin: {
            // az argumentumok tulajdonjoga a futtatókörnyezetre száll
            vector<string> vals;
            for (auto& a : e.args) vals.push_back(expr(a));
            string call;
            switch (e.builtin) {
                case Builtin::IoSor: call = "call ptr @aur_io_sor()"; break;
                case Builtin::IdoVar: call = cat("call ptr @aur_ido_var(i64 ", vals[0], ")"); break;
                case Builtin::IdoUtana: emit(cat("call void @aur_ido_utana(i64 ", vals[0], ", ptr ", vals[1], ")")); return "";
                case Builtin::IdoMost: call = "call i64 @aur_ido_most()"; break;
                case Builtin::IdoMind: call = cat("call ptr @aur_ido_mind(ptr ", vals[0], ", ptr ", list_type_desc(program, e.ty.a[0].a[0]), ")"); break;
                case Builtin::FajlOlvas: call = cat("call ptr @aur_fajl_olvas(ptr ", vals[0], ")"); break;
                case Builtin::FajlIr: call = cat("call ptr @aur_fajl_ir(ptr ", vals[0], ", ptr ", vals[1], ")"); break;
                case Builtin::FajlOlvasBajtok: call = cat("call ptr @aur_fajl_olvas_bajtok(ptr ", vals[0], ")"); break;
                case Builtin::FajlIrBajtok: call = cat("call ptr @aur_fajl_ir_bajtok(ptr ", vals[0], ", ptr ", vals[1], ")"); break;
                case Builtin::IoArgumentumok: call = "call ptr @aur_io_argumentumok()"; break;
                case Builtin::IoKilep: emit(cat("call void @aur_io_kilep(i64 ", vals[0], ")")); return "";
                case Builtin::RendszerIndit: call = cat("call ptr @aur_rendszer_indit(ptr ", vals[0], ", ptr ", vals[1], ")"); break;
                case Builtin::RendszerFuttat: call = cat("call ptr @aur_rendszer_futtat(ptr ", vals[0], ", ptr ", vals[1], ")"); break;
                case Builtin::RendszerKimenet: call = cat("call ptr @aur_rendszer_kimenet(ptr ", vals[0], ", ptr ", vals[1], ")"); break;
                case Builtin::RendszerFut: case Builtin::RendszerLeallit: {
                    const char* f = e.builtin == Builtin::RendszerFut ? "fut" : "leallit";
                    string r = emit_tmp(cat("call i64 @aur_rendszer_", f, "(i64 ", vals[0], ")"));
                    return emit_tmp(cat("icmp ne i64 ", r, ", 0"));
                }
                case Builtin::FajlLetezik: {
                    string r = emit_tmp(cat("call i64 @aur_fajl_letezik(ptr ", vals[0], ")"));
                    return emit_tmp(cat("icmp ne i64 ", r, ", 0"));
                }
            }
            return emit_tmp(call);
        }
    }
    return "";
}

string Codegen::result_is_ok(const string& r) {
    string addr = emit_tmp(cat("getelementptr inbounds i8, ptr ", r, ", i64 ", HEADER));
    string ok = emit_tmp(cat("load i64, ptr ", addr));
    return emit_tmp(cat("icmp ne i64 ", ok, ", 0"));
}

// A sikeres T! érték tartalma saját referenciaként; a T! objektumot elengedi.
string Codegen::result_take_value(const string& r, const Ty& ty) {
    if (ty.k == TyK::Void) { release(r); return ""; }
    string addr = emit_tmp(cat("getelementptr inbounds i8, ptr ", r, ", i64 ", HEADER + 8));
    string v = load_slot(addr, ty);
    if (ty.is_ref()) retain(v);
    release(r);
    return v;
}

// `kif else e => kezelo`
string Codegen::else_expr(const TExpr& value, optional<LocalId> err_local, const ElseHandler& handler, const Ty& ty) {
    string r = expr(value);
    optional<string> slot;
    if (ty.k != TyK::Void) {
        string s = tmp();
        extra_allocas += cat("  ", s, " = alloca ", llvm_type(ty), "\n");
        slot = s;
    }
    string ok = result_is_ok(r);
    string ok_l = label("else.ok");
    string err_l = label("else.err");
    string end_l = label("else.end");
    terminate(cat("br i1 ", ok, ", label %", ok_l, ", label %", err_l));

    start_block(ok_l);
    string v = result_take_value(r, ty);
    if (slot) emit(cat("store ", llvm_type(ty), " ", v, ", ptr ", *slot));
    terminate("br label %" + end_l);

    start_block(err_l);
    if (err_local) {
        string addr = emit_tmp(cat("getelementptr inbounds i8, ptr ", r, ", i64 ", HEADER + 16));
        string msg = emit_tmp("load ptr, ptr " + addr);
        retain(msg);
        string local = slots[*err_local];
        string old = emit_tmp("load ptr, ptr " + local);
        emit(cat("store ptr ", msg, ", ptr ", local));
        release(old);
    }
    release(r);
    if (!handler.block) {
        string hv = expr(*handler.expr);
        if (slot) emit(cat("store ", llvm_type(ty), " ", hv, ", ptr ", *slot));
        else if (handler.expr->ty.is_ref()) release(hv);
    } else {
        block(handler.stmts);
        if (handler.last && slot) {
            string hv = expr(*handler.last);
            emit(cat("store ", llvm_type(ty), " ", hv, ", ptr ", *slot));
        }
    }
    if (!terminated) terminate("br label %" + end_l);

    start_block(end_l);
    if (slot) return emit_tmp(cat("load ", llvm_type(ty), ", ptr ", *slot));
    return "";
}
