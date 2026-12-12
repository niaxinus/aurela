// Típusellenőrző, 5. rész: hívások feloldása és ellenőrzése.
#include "typeck_int.hpp"

namespace {
Callee cal(CK k) { Callee c; c.k = k; return c; }
}

// A hívott kifejezés feloldása. Visszaadja a célpontot és a megjelenítendő nevet.
std::pair<Callee, string> FnChecker::callee(const Expr& callee_e, Pos pos) {
    auto from_symbol = [&](const Symbol* sym, string full) -> std::pair<Callee, string> {
        if (!sym) throw CompileError(pos, "ismeretlen függvény: '" + full + "'");
        switch (sym->k) {
            case SymK::Function: { Callee c = cal(CK::Function); c.f = &sym->fn; return {std::move(c), full}; }
            case SymK::Record: { Callee c = cal(CK::Record); c.idx = sym->id; return {std::move(c), full}; }
            case SymK::GenFn: { Callee c = cal(CK::GenFn); c.idx = sym->id; return {std::move(c), full}; }
            case SymK::GenRecord: { Callee c = cal(CK::GenRecord); c.idx = sym->id; return {std::move(c), full}; }
            // függvény típusú konstans vagy modulváltozó
            case SymK::Const:
                if (sym->value.ty().k == TyK::Fn) { Callee c = cal(CK::Value); c.value = sym->value.to_expr(); return {std::move(c), full}; }
                break;
            case SymK::Global:
                if (sym->ty.k == TyK::Fn) { Callee c = cal(CK::Value); TExpr g(XK::Global, sym->ty); g.id = sym->id; c.value = std::move(g); return {std::move(c), full}; }
                break;
            default: break;
        }
        throw CompileError(pos, "a(z) '" + full + "' nem függvény");
    };
    // `f[int](x)` / `Par[int](…)`: generikus sablon kiírt típusargumentummal
    if (callee_e.kind == EK::Index) {
        const Expr& base = *callee_e.x;
        const Expr& tipus = *callee_e.y;
        const Symbol* sym = nullptr;
        if (base.kind == EK::Name && !is_variable(base.s)) sym = module_symbol(base.s);
        else if (base.kind == EK::Field) {
            if (auto m = module_alias(*base.x)) sym = qualified(*m, base.s, base.pos);
        }
        if (sym && (sym->k == SymK::GenFn || sym->k == SymK::GenRecord)) {
            auto te = kifejezes_tipusa(tipus);
            if (!te) throw CompileError(tipus.pos, "a szögletes zárójelben egy típusnév álljon, pl. f[int](x)");
            Ty t = program->resolve_type_p(module, *imports, *te, tp);
            if (sym->k == SymK::GenFn) { Callee c = cal(CK::GenFn); c.idx = sym->id; c.kiirt = t; return {std::move(c), "generikus függvény"}; }
            Callee c = cal(CK::GenRecord); c.idx = sym->id; c.kiirt_v = vector<Ty>{t};
            return {std::move(c), "generikus rekord"};
        }
    }
    // `csatorna[T](n)`: a szögletes zárójelben az elemtípus
    if (callee_e.kind == EK::Index) {
        const Expr& base = *callee_e.x;
        if (base.kind == EK::Name && base.s == "csatorna" && !is_variable(base.s) && !module_symbol(base.s)) {
            auto te = kifejezes_tipusa(*callee_e.y);
            if (!te) throw CompileError(callee_e.y->pos, "a csatorna elemtípusa egy típusnév, pl. csatorna[int](16)");
            Ty t = program->resolve_type_p(module, *imports, *te, tp);
            Callee c = cal(CK::Csatorna); c.kiirt = t;
            return {std::move(c), "csatorna"};
        }
    }
    switch (callee_e.kind) {
        case EK::Name: {
            const string& name = callee_e.s;
            if (is_variable(name)) {
                TExpr v = value_expect(callee_e, nullptr);
                if (v.ty.k != TyK::Fn) throw CompileError(pos, "a(z) '" + name + "' változó, nem függvény ('" + v.ty.name() + "')");
                Callee c = cal(CK::Value); c.value = std::move(v);
                return {std::move(c), name};
            }
            if (auto t = Ty::from_name(name)) { Callee c = cal(CK::Cast); c.ty = *t; return {std::move(c), name}; }
            if (name == "len") return {cal(CK::Len), name};
            auto nm = imports->names.find(name);
            if (nm != imports->names.end() && nm->second.builtin) {
                Callee c = cal(CK::Builtin); c.module = nm->second.name; c.name = name;
                return {std::move(c), name};
            }
            if (name == "csatorna" && !module_symbol(name)) return {cal(CK::Csatorna), name};
            // `bajtok(...)`: a bájtsor létrehozása, ha nincs ilyen nevű függvény a modulban
            if (name == "bajtok" && !module_symbol(name)) { Callee c = cal(CK::Cast); c.ty = Ty::Bajtok(); return {std::move(c), name}; }
            // `atom(...)` (3.5): ugyanígy környezetfüggő
            if (name == "atom" && !module_symbol(name)) { Callee c = cal(CK::Cast); c.ty = Ty::Atom(); return {std::move(c), name}; }
            return from_symbol(module_symbol(name), name);
        }
        case EK::Field: {
            const Expr& base = *callee_e.x;
            const string& name = callee_e.s;
            if (auto eid = enum_of(base)) {
                Callee c = cal(CK::Valtozat); c.idx = *eid; c.name = name;
                return {std::move(c), program->enums[*eid].name + "." + name};
            }
            if (auto rid = packed_of(base)) {
                Callee c = cal(CK::Packed); c.idx = *rid; c.name = name;
                return {std::move(c), program->records[*rid].name + "." + name};
            }
            if (auto m = module_alias(base)) {
                string full = *m + "." + name;
                const Symbol* s = qualified(*m, name, pos);
                if (!s) {
                    auto al = imports->aliases.find(*m);
                    if (al != imports->aliases.end() && al->second.builtin && builtin_exists(al->second.name, name)) {
                        Callee c = cal(CK::Builtin); c.module = al->second.name; c.name = name;
                        return {std::move(c), full};
                    }
                    throw CompileError(pos, "ismeretlen függvény: '" + full + "'");
                }
                return from_symbol(s, full);
            }
            return method(base, name, pos);
        }
        default: {
            TExpr v = value_expect(callee_e, nullptr);
            if (v.ty.k != TyK::Fn) throw CompileError(pos, "'" + v.ty.name() + "' típusú érték nem hívható");
            Callee c = cal(CK::Value); c.value = std::move(v);
            return {std::move(c), "függvényérték"};
        }
    }
}

// Pont-szintaxisú hívás: `fogado.nev(...)`.
std::pair<Callee, string> FnChecker::method(const Expr& recv, const string& name, Pos pos) {
    if (auto bm = bpf_map(recv)) {
        Callee c = cal(CK::BpfMap); c.idx = std::get<0>(*bm); c.name = name; c.ty = std::get<1>(*bm);
        return {std::move(c), name};
    }
    auto rt = [&](const char* func, TExpr v, vector<Ty> params, Ty ret, uint32_t bits, bool sor) {
        Callee c = cal(CK::Rt); c.func = func; c.recv = std::move(v); c.params = std::move(params); c.ret = std::move(ret); c.bits = bits; c.sor = sor;
        return std::pair<Callee, string>{std::move(c), name};
    };
    if (name == "push" || name == "pop" || name == "hozzafuz") {
        std::pair<TPlace, Ty> pt;
        try { pt = place(recv); }
        catch (CompileError&) { throw CompileError(pos, "a(z) '" + name + "' csak változóban vagy mezőben tárolt listán hívható"); }
        auto& [pl, ty] = pt;
        if (ty.k == TyK::Bajtok) {
            Callee c = cal(CK::ListMut);
            c.lm = name == "push" ? ListMut::BajtPush : name == "pop" ? ListMut::BajtPop : ListMut::BajtHozzafuz;
            c.place = std::move(pl); c.ty = u8_ty();
            return {std::move(c), name};
        }
        if (name == "hozzafuz") throw CompileError(pos, "a(z) 'hozzafuz' bájtsoron hívható, ez '" + ty.name() + "'");
        if (ty.k != TyK::List) throw CompileError(pos, "a(z) '" + name + "' csak listán hívható, ez '" + ty.name() + "'");
        Callee c = cal(name == "push" ? CK::Push : CK::Pop);
        c.ty = ty.a[0]; c.place = std::move(pl);
        return {std::move(c), name};
    }
    if (name == "torol" || name == "beszur") {
        std::pair<TPlace, Ty> pt;
        try { pt = place(recv); }
        catch (CompileError&) { throw CompileError(pos, "a(z) '" + name + "' csak változóban vagy mezőben tárolt listán hívható"); }
        auto& [pl, ty] = pt;
        if (ty.k == TyK::Map && name == "torol") {
            Callee c = cal(CK::ListMut); c.lm = ListMut::MapTorol; c.place = std::move(pl); c.ty = ty.a[0];
            return {std::move(c), name};
        }
        if (ty.k != TyK::List) throw CompileError(pos, "a(z) '" + name + "' csak listán hívható, ez '" + ty.name() + "'");
        Callee c = cal(CK::ListMut); c.lm = name == "torol" ? ListMut::Torol : ListMut::Beszur; c.place = std::move(pl); c.ty = ty.a[0];
        return {std::move(c), name};
    }
    if (name == "len") {
        TExpr v = value_expect(recv, nullptr);
        Callee c = cal(CK::Len); c.recv = std::move(v);
        return {std::move(c), name};
    }
    TExpr v = value_expect(recv, nullptr);
    if (v.ty.k == TyK::BpfKorny) {
        Callee c = bpf_metodus(v.ty.korny, std::move(v), name, pos);
        return {std::move(c), name};
    }
    if (v.ty.k == TyK::BpfUt) {
        BpfOp op;
        if (name == "vegzodik") op.k = BpfOpK::UtVegzodik;
        else if (name == "kezdodik") op.k = BpfOpK::UtKezdodik;
        else throw CompileError(pos, "a(z) 'bpf.Ut' típusnak nincs '" + name + "' metódusa (van: vegzodik, kezdodik)");
        Callee c = cal(CK::BpfUt); c.bop = op; c.recv = std::move(v);
        return {std::move(c), name};
    }
    // C++-szerű feladatkezelés (3.5, std::future): get / wait / wait_for / kesz
    if (v.ty.k == TyK::Task) {
        Ty eredmeny = v.ty.a[0];
        if (name == "get") {
            if (!get_hely) get_hely = pos;
            Callee c = cal(CK::TaskGet); c.recv = std::move(v); c.ty = eredmeny;
            return {std::move(c), name};
        }
        if (name == "wait") { if (!get_hely) get_hely = pos; return rt("task_var", std::move(v), {}, Ty::Void(), 0, false); }
        if (name == "wait_for") { if (!get_hely) get_hely = pos; return rt("task_var_ig", std::move(v), {Ty::Int()}, Ty::Bool(), 0, false); }
        if (name == "kesz") return rt("task_kesz", std::move(v), {}, Ty::Bool(), 0, false);
        throw CompileError(pos, "a feladatnak (Task) nincs '" + name + "' metódusa (van: get, wait, wait_for, kesz)");
    }
    if (v.ty.k == TyK::Csatorna) {
        Ty elem = v.ty.a[0];
        if (name == "kuld") return rt("csatorna_kuld", std::move(v), {elem}, Ty::Task(Ty::Void()), 0b10, true);
        if (name == "fogad") return rt("csatorna_fogad", std::move(v), {}, Ty::Task(Ty::hibas(elem)), 0, false);
        if (name == "lezar") return rt("csatorna_lezar", std::move(v), {}, Ty::Void(), 0, false);
        if (name == "hossz") return rt("csatorna_hossz", std::move(v), {}, Ty::Int(), 0, false);
        throw CompileError(pos, "a csatornának nincs '" + name + "' metódusa (van: kuld, fogad, lezar, hossz)");
    }
    // beépített string- és listametódusok
    if (v.ty.k == TyK::Str) {
        if (auto m = str_method(name)) return rt(m->rt, std::move(v), m->params, m->ret, 0, false);
    }
    if (v.ty.k == TyK::Map) {
        Ty k = v.ty.a[0], val = v.ty.a[1];
        if (name == "van") return rt("map_has", std::move(v), {k}, Ty::Bool(), 0b10, false);
        if (name == "kap") return rt("map_get_or", std::move(v), {k, val}, val, 0b110 | RET_BITS, false);
        if (name == "kulcsok") return rt("map_keys", std::move(v), {}, Ty::List(k), 0, false);
        if (name == "ertekek") return rt("map_values", std::move(v), {}, Ty::List(val), 0, false);
    }
    if (v.ty.k == TyK::Bajtok) {
        if (auto m = bajtok_method(name)) return rt(m->rt, std::move(v), m->params, m->ret, 0, m->sor);
    }
    if (v.ty.k == TyK::List) {
        auto m = list_method(name, v.ty.a[0]);
        if (m) {
            if (m->hiba) throw CompileError(pos, *m->hiba);
            return rt(m->rt, std::move(v), m->params, m->ret, m->bits, false);
        }
    }
    // beépített listafüggvények
    if (v.ty.k == TyK::List) {
        optional<ListOp> op;
        if (name == "each") op = ListOp::Each;
        else if (name == "map") op = ListOp::Map;
        else if (name == "filter") op = ListOp::Filter;
        else if (name == "reduce") op = ListOp::Reduce;
        else if (name == "par_map") op = ListOp::ParMap;
        else if (name == "par_filter") op = ListOp::ParFilter;
        else if (name == "par_reduce") op = ListOp::ParReduce;
        if (op) {
            Callee c = cal(CK::ListOp); c.lop = *op; c.ty = v.ty.a[0]; c.recv = std::move(v);
            return {std::move(c), name};
        }
    }
    // függvény típusú rekordmező hívása: `r.kezelo(x)`
    if (v.ty.k == TyK::Record) {
        const auto fields = program->records[v.ty.id].fields;
        for (size_t idx = 0; idx < fields.size(); idx++) {
            if (fields[idx].first == name && fields[idx].second.k == TyK::Fn) {
                Ty fty = fields[idx].second;
                TExpr field(XK::Field, fty); field.x = Box<TExpr>(std::move(v)); field.id = idx;
                Callee c = cal(CK::Value); c.value = std::move(field);
                return {std::move(c), name};
            }
        }
    }
    // 1. látható függvény (saját modul vagy előtag nélküli import)
    if (const Symbol* s = module_symbol(name)) {
        if (s->k == SymK::Function) { Callee c = cal(CK::Function); c.f = &s->fn; c.recv = std::move(v); return {std::move(c), name}; }
        if (s->k == SymK::GenFn) { Callee c = cal(CK::GenFn); c.idx = s->id; c.recv = std::move(v); return {std::move(c), name}; }
    }
    // 2/b. a fogadó felsorolt típusának modulja
    if (v.ty.k == TyK::Enum) {
        size_t mi = program->enum_module[v.ty.id];
        auto& syms = program->infos[mi].symbols;
        auto it = syms.find(name);
        if (it != syms.end() && it->second.k == SymK::Function) {
            const FnInfo& f = it->second.fn;
            if (f.is_public || mi == module) {
                Callee c = cal(CK::Function); c.f = &f; c.recv = std::move(v);
                return {std::move(c), program->infos[mi].name + "." + name};
            }
            throw private_error(name, program->infos[mi].name, pos);
        }
        throw CompileError(pos, "nincs '" + name + "' függvény a(z) '" + v.ty.name_ + "' típushoz");
    }
    // 2. a fogadó rekordtípusának modulja
    if (v.ty.k == TyK::Record) {
        size_t mi = program->record_module[v.ty.id];
        auto& syms = program->infos[mi].symbols;
        auto it = syms.find(name);
        if (it != syms.end() && it->second.k == SymK::GenFn && (it->second.is_public || mi == module)) {
            Callee c = cal(CK::GenFn); c.idx = it->second.id; c.recv = std::move(v);
            return {std::move(c), program->infos[mi].name + "." + name};
        }
        if (it != syms.end() && it->second.k == SymK::Function) {
            const FnInfo& f = it->second.fn;
            if (f.is_public || mi == module) {
                Callee c = cal(CK::Function); c.f = &f; c.recv = std::move(v);
                return {std::move(c), program->infos[mi].name + "." + name};
            }
            throw private_error(name, program->infos[mi].name, pos);
        }
        throw CompileError(pos, "nincs '" + name + "' függvény a(z) '" + v.ty.name_ + "' típushoz (keresve: a látható függvények és a(z) '" + program->infos[mi].name + "' modul)");
    }
    throw CompileError(pos, "nincs '" + name + "' függvény a(z) '" + v.ty.name() + "' típushoz");
}

TExpr FnChecker::call(const Expr& callee_expr, const vector<Arg>& args, Pos pos, const Ty* expected) {
    if (callee_expr.kind == EK::Name && callee_expr.s == "hiba" && !is_variable(callee_expr.s)) return make_error(args, pos, expected);
    auto [callee_, full] = callee(callee_expr, pos);
    Callee& c = callee_;
    if (const_ctx && c.k != CK::Cast && c.k != CK::Record)
        throw CompileError(pos, "konstans kifejezésben függvényhívás nem állhat (csak átváltás és rekord létrehozása)");
    if (c.k == CK::Record) return record_ctor(c.idx, full, args, pos);
    if (c.k == CK::GenRecord) return gen_rekord(c.idx, c.kiirt_v, full, args, pos, expected);
    if (c.k == CK::GenFn) return gen_hivas(c.idx, c.recv, c.kiirt, args, pos, full);
    if (c.k == CK::Valtozat) return valtozat_letrehoz(c.idx, c.name, args, pos, true);
    for (auto& a : args)
        if (a.name) throw CompileError(a.name->second, "név szerinti argumentum csak rekord és változat létrehozásánál használható");
    auto arity = [&](size_t n) {
        if (args.size() != n)
            throw CompileError(pos, "a(z) '" + full + "' " + std::to_string(n) + " argumentumot vár, de " + std::to_string(args.size()) + " kapott");
    };
    // egy argumentum kiértékelése a várt típussal
    auto arg_ty = [&](const Arg& a, const Ty& ty) {
        TExpr v = value_expect(*a.value, &ty);
        expect(v, ty, a.value->pos);
        return v;
    };
    switch (c.k) {
        case CK::Cast: {
            if (c.ty.k == TyK::Bajtok) return bajtok_letrehoz(args, pos);
            // atom("név") (3.5): atom szövegből (futásidőben, nevenként egyszer létrehozva)
            if (c.ty.k == TyK::Atom) {
                arity(1);
                TExpr v = value_expect(*args[0].value, nullptr);
                if (v.ty.k == TyK::Atom) return v;
                if (v.ty.k == TyK::Str) return rt_call("atom_szovegbol", {std::move(v)}, Ty::Atom());
                throw CompileError(pos, "'" + v.ty.name() + "' nem alakítható 'atom' típusúvá (csak string)");
            }
            arity(1);
            TExpr v = value_expect(*args[0].value, nullptr);
            const Ty& target = c.ty;
            bool fix = target.k == TyK::Fixed || target.k == TyK::F32 || v.ty.k == TyK::Fixed || v.ty.k == TyK::F32;
            bool allowed;
            switch (target.k) {
                case TyK::Int: allowed = v.ty.k == TyK::Int || v.ty.k == TyK::Float || v.ty.k == TyK::Bool || v.ty.k == TyK::Fixed || v.ty.k == TyK::F32; break;
                case TyK::Float: allowed = v.ty.k == TyK::Int || v.ty.k == TyK::Float || v.ty.k == TyK::Fixed || v.ty.k == TyK::F32; break;
                case TyK::Fixed: case TyK::F32: allowed = szamtipus(v.ty); break;
                case TyK::Str: allowed = true; break;
                default: allowed = v.ty == target;
            }
            if (!allowed) throw CompileError(pos, "'" + v.ty.name() + "' nem alakítható '" + target.name() + "' típusúvá");
            if (v.ty == target) return v;
            if (fix && target.k != TyK::Str) { TExpr r(XK::Atvalt, target); r.x = Box<TExpr>(std::move(v)); r.line = pos.line; return r; }
            return wrap1(XK::Cast, target, std::move(v));
        }
        case CK::Len: {
            TExpr v;
            if (c.recv) { arity(0); v = std::move(*c.recv); }
            else { arity(1); v = value_expect(*args[0].value, nullptr); }
            if (!(v.ty.k == TyK::List || v.ty.k == TyK::Str || v.ty.k == TyK::Map || v.ty.k == TyK::Bajtok))
                throw CompileError(pos, "len() listát, stringet vagy szótárt vár, nem '" + v.ty.name() + "'");
            return wrap1(XK::Len, Ty::Int(), std::move(v));
        }
        case CK::Push: {
            arity(1);
            TExpr v = arg_ty(args[0], c.ty);
            TExpr r(XK::Push, Ty::Void()); r.place = Box<TPlace>(std::move(*c.place)); r.x = Box<TExpr>(std::move(v));
            return r;
        }
        case CK::Pop: {
            arity(0);
            TExpr r(XK::Pop, c.ty); r.place = Box<TPlace>(std::move(*c.place)); r.line = pos.line;
            return r;
        }
        case CK::Function: {
            const FnInfo& f = *c.f;
            if (f.kulso) {
                if (c.recv) throw CompileError(pos, "extern függvény nem hívható pont-szintaxissal");
                arity(f.params.size());
                vector<TExpr> targs;
                for (size_t i = 0; i < args.size(); i++) targs.push_back(arg_ty(args[i], f.params[i]));
                TExpr r(XK::KulsoHivas, f.ret); r.s = f.symbol; r.args = std::move(targs);
                return r;
            }
            if (f.bpf) throw CompileError(pos, "a(z) '" + full + "' BPF-program a kernelben fut, nem hívható; betöltés: bpf.betolt(" + full + ", …)");
            if (f.is_entry_main) throw CompileError(pos, "a 'main' függvény nem hívható");
            vector<TExpr> targs;
            size_t first = 0;
            if (c.recv) {
                if (f.params.empty()) throw CompileError(pos, "a(z) '" + full + "' paraméter nélküli, nem hívható pont-szintaxissal");
                expect(*c.recv, f.params[0], callee_expr.pos);
                targs.push_back(std::move(*c.recv));
                first = 1;
            }
            size_t rest = f.params.size() - first;
            if (rest != args.size())
                throw CompileError(pos, "a(z) '" + full + "' " + std::to_string(rest) + " argumentumot vár, de " + std::to_string(args.size()) + " kapott");
            for (size_t i = 0; i < args.size(); i++) targs.push_back(arg_ty(args[i], f.params[first + i]));
            if (f.is_async) {
                // async függvény hívása: a feladat elindul, az eredmény Task[T]
                TExpr r(XK::Spawn, Ty::Task(f.ret)); r.s = f.symbol; r.args = std::move(targs); r.b = false;
                return r;
            }
            TExpr r(XK::Call, f.ret); r.s = f.symbol; r.args = std::move(targs);
            return r;
        }
        case CK::Value: {
            TExpr f = std::move(*c.value);
            vector<Ty> params = f.ty.a;
            Ty rt = f.ty.ret();
            arity(params.size());
            vector<TExpr> targs;
            for (size_t i = 0; i < args.size(); i++) targs.push_back(arg_ty(args[i], params[i]));
            TExpr r(XK::CallValue, rt); r.x = Box<TExpr>(std::move(f)); r.args = std::move(targs);
            return r;
        }
        case CK::ListOp: return list_op(c.lop, std::move(*c.recv), c.ty, args, full, pos);
        case CK::Builtin:
            if (c.module == "io" && c.name == "print") {
                arity(1);
                TExpr v = value_expect(*args[0].value, nullptr);
                return wrap1(XK::Print, Ty::Void(), std::move(v));
            }
            return builtin(c.module, c.name, args, full, pos);
        case CK::Rt: {
            arity(c.params.size());
            vector<TExpr> targs;
            targs.push_back(std::move(*c.recv));
            for (size_t i = 0; i < args.size(); i++) targs.push_back(arg_ty(args[i], c.params[i]));
            if (c.sor) targs.push_back(int_expr((int64_t)pos.line));
            return rt_call(c.func, std::move(targs), c.ret, c.bits);
        }
        case CK::TaskGet: {
            arity(0);
            return wrap1(XK::Await, c.ty, std::move(*c.recv));
        }
        case CK::ListMut: {
            vector<Ty> params;
            switch (c.lm) {
                case ListMut::Torol: params = {Ty::Int()}; break;
                case ListMut::Beszur: params = {Ty::Int(), c.ty}; break;
                case ListMut::MapTorol: params = {c.ty}; break;  // itt az elem a kulcstípus
                case ListMut::BajtIr: params = {Ty::Int(), u8_ty()}; break;
                case ListMut::BajtPush: params = {u8_ty()}; break;
                case ListMut::BajtPop: params = {}; break;
                case ListMut::BajtHozzafuz: params = {Ty::Bajtok()}; break;
            }
            arity(params.size());
            vector<TExpr> targs;
            for (size_t i = 0; i < args.size(); i++) targs.push_back(arg_ty(args[i], params[i]));
            TExpr r(XK::ListMut, c.lm == ListMut::BajtPop ? u8_ty() : Ty::Void());
            r.listmut = c.lm; r.place = Box<TPlace>(std::move(*c.place)); r.args = std::move(targs); r.line = pos.line;
            return r;
        }
        case CK::Packed: return packed_hivas(c.idx, c.name, args, full, pos);
        case CK::BpfUt: {
            arity(1);
            const Expr& a0 = *args[0].value;
            if (a0.kind != EK::Str) throw CompileError(a0.pos, "az útvonal mintája szövegliterál legyen (a BPF-kód fordításkor ismert bájtokkal hasonlít)");
            if (a0.s.empty() || a0.s.size() > 200) throw CompileError(a0.pos, "a minta 1 … 200 bájt lehet");
            TExpr m(XK::Str, Ty::Str()); m.s = a0.s;
            TExpr r(XK::Bpf, Ty::Bool()); r.bpfop = c.bop; r.args.push_back(std::move(*c.recv)); r.args.push_back(std::move(m));
            return r;
        }
        case CK::Csatorna: {
            optional<Ty> elem;
            if (c.kiirt) elem = c.kiirt;
            else if (expected && expected->k == TyK::Csatorna) elem = expected->a[0];
            if (!elem) throw CompileError(pos, "a csatorna elemtípusa nem kikövetkeztethető; írd ki: csatorna[int](16) vagy cs: Csatorna[int] = csatorna(16)");
            arity(1);
            TExpr n = arg_ty(args[0], Ty::Int());
            return rt_call("csatorna_uj", {std::move(n), int_expr(elem->fajta())}, Ty::Csatorna(*elem));
        }
        case CK::Bpf: {
            if (!c.mezo) {
                arity(0);
                TExpr r(XK::Bpf, c.ty); r.bpfop = c.bop; r.args.push_back(std::move(*c.recv));
                return r;
            }
            arity(1);
            TExpr off = arg_ty(args[0], Ty::Int());
            int64_t n;
            try {
                ConstVal cv = fold(off);
                if (cv.k != CVK::Int) throw StrHiba{""};
                n = cv.i;
            } catch (StrHiba&) {
                throw CompileError(args[0].value->pos, "a tracepoint mezőjének / a horog argumentumának sorszáma fordításkor ismert legyen (a kernel ellenőrzője csak állandó eltolást fogad el)");
            }
            if (c.bop.k == BpfOpK::Arg || c.bop.k == BpfOpK::Utvonal) {
                if (!(n >= 0 && n < 12)) throw CompileError(args[0].value->pos, "a horog argumentumának sorszáma 0 … 11 lehet, nem " + std::to_string(n));
                BpfOp op = c.bop; op.n = (uint32_t)n;
                TExpr r(XK::Bpf, c.ty); r.bpfop = op; r.args.push_back(std::move(*c.recv));
                return r;
            }
            if (n < 0 || n > 4096) throw CompileError(args[0].value->pos, "a tracepoint mezőjének eltolása 0 … 4096 lehet, nem " + std::to_string(n));
            TExpr r(XK::Bpf, c.ty); r.bpfop = c.bop; r.args.push_back(std::move(*c.recv)); r.args.push_back(int_expr(n));
            return r;
        }
        case CK::BpfMap: {
            const BpfMap& m = program->bpf_mapok[c.idx];
            if (m.gyuru) {
                RecordId rid = *m.gyuru;
                Ty rec_ty = Ty::Record(rid, program->records[rid].name);
                if (c.name == "kuld") {
                    arity(1);
                    TExpr v = arg_ty(args[0], rec_ty);
                    return rt_call("bpf_gyuru_kuld", {int_expr((int64_t)c.idx), std::move(v)}, Ty::Void());
                }
                if (c.name == "fogad") {
                    arity(1);
                    TExpr ms = arg_ty(args[0], Ty::Int());
                    string func = m.nev + ".fogad";
                    kep.hiv(func, pos);
                    TExpr r(XK::Call, Ty::hibas(rec_ty)); r.s = func; r.args.push_back(std::move(ms));
                    return r;
                }
                string g = rovid(m.nev);
                throw CompileError(pos, "a gyűrűpuffer műveletei: " + g + ".kuld(rekord) (a BPF-programban), " + g + ".fogad(ms) (a vezérlőben)");
            }
            const char* func; Ty ty; bool kulcs;
            if (c.name == "van") { func = "bpf_map_van"; ty = Ty::Bool(); kulcs = true; }
            else if (c.name == "torol") { func = "bpf_map_torol"; ty = Ty::Void(); kulcs = true; }
            else if (c.name == "kulcsok") { func = "bpf_map_kulcsok"; ty = Ty::List(c.ty); kulcs = false; }
            else throw CompileError(pos, bpf_map_hiba(full));
            vector<TExpr> targs{int_expr((int64_t)c.idx)};
            if (kulcs) { arity(1); targs.push_back(arg_ty(args[0], c.ty)); } else arity(0);
            targs.push_back(int_expr((int64_t)pos.line));
            return rt_call(func, std::move(targs), ty);
        }
        default: break;
    }
    throw CompileError(pos, "belső hiba: feloldatlan hívás");
}

// Generikus függvény hívása: a típusparaméterek az argumentumokból (egyesítéssel), majd a példány és a hívás.
TExpr FnChecker::gen_hivas(size_t gi, optional<TExpr> recv, optional<Ty> kiirt, const vector<Arg>& args, Pos pos, const string& full) {
    Checker* pr = program;
    const GenFn& g = pr->gen_fns[gi];
    const vector<string>& tparams = g.ast->tipus_parameterek;
    const Imports& imps = *pr->importok[g.modul];
    size_t adott = args.size() + (recv ? 1 : 0);
    if (adott != g.ast->params.size())
        throw CompileError(pos, "a(z) '" + full + "' " + std::to_string(g.ast->params.size()) + " argumentumot vár, de " + std::to_string(adott) + " kapott");
    TyMap subst;
    if (kiirt) {
        if (tparams.size() != 1)
            throw CompileError(pos, "a(z) '" + full + "' " + std::to_string(tparams.size()) + " típusparaméterű; a típusok az argumentumokból adódnak");
        subst[tparams[0]] = *kiirt;
    }
    vector<std::pair<TExpr, Pos>> ertekek;
    size_t kov = 0;
    for (size_t i = 0; i < g.ast->params.size(); i++) {
        const Param& p = g.ast->params[i];
        TExpr v; Pos vpos;
        if (i == 0 && recv) { v = *recv; vpos = pos; }
        else {
            const Arg& a = args[kov++];
            if (a.name) throw CompileError(a.name->second, "név szerinti argumentum csak rekord és változat létrehozásánál használható");
            // a várt típus a már ismert típusparaméterekkel (lambdánál a még ismeretlenek helyén Unknown)
            optional<Ty> vart;
            try {
                if (a.value->kind == EK::Lambda) {
                    TyMap u = subst;
                    for (auto& t : tparams) u.emplace(t, Ty::Unknown());
                    vart = pr->resolve_type_p(g.modul, imps, p.ty, u);
                } else vart = pr->resolve_type_p(g.modul, imps, p.ty, subst);
            } catch (CompileError&) { vart = std::nullopt; }
            v = value_expect(*a.value, vart ? &*vart : nullptr);
            vpos = a.value->pos;
        }
        if (auto m = pr->egyesit(p.ty, v.ty, tparams, subst)) throw CompileError(vpos, *m);
        ertekek.emplace_back(std::move(v), vpos);
    }
    for (auto& t : tparams)
        if (!subst.count(t))
            throw CompileError(pos, "a(z) '" + t + "' típusparaméter nem kikövetkeztethető ebből a hívásból; írd ki: " + full + "[típus](…)");
    vector<Ty> tys;
    for (auto& t : tparams) tys.push_back(subst.at(t));
    megkotes_ellenoriz(tparams, g.ast->megkotesek, tys, full, pos);
    FnPeldany pd = pr->fn_peldany(gi, tys);
    for (size_t i = 0; i < ertekek.size(); i++) expect(ertekek[i].first, pd.params[i], ertekek[i].second);
    vector<TExpr> targs;
    for (auto& e : ertekek) targs.push_back(std::move(e.first));
    if (pd.is_async) {
        TExpr r(XK::Spawn, Ty::Task(pd.ret)); r.s = pd.symbol; r.args = std::move(targs); r.b = false;
        return r;
    }
    TExpr r(XK::Call, pd.ret); r.s = pd.symbol; r.args = std::move(targs);
    return r;
}

// Generikus rekord létrehozása: a típusargumentumok kiírva, a várt típusból, vagy a mezőértékekből adódnak.
TExpr FnChecker::gen_rekord(size_t gi, optional<vector<Ty>> kiirt, const string& full, const vector<Arg>& args, Pos pos, const Ty* expected) {
    Checker* pr = program;
    const GenRec& g = pr->gen_records[gi];
    if (kiirt) {
        RecordId id = pr->rekord_peldany(gi, *kiirt, pos);
        return record_ctor(id, full, args, pos);
    }
    if (expected && expected->k == TyK::Record) {
        auto it = pr->peldany_rekord_info.find(expected->id);
        if (it != pr->peldany_rekord_info.end() && it->second.first == gi) return record_ctor(expected->id, full, args, pos);
    }
    const vector<string>& tparams = g.ast->tipus_parameterek;
    const Imports& imps = *pr->importok[g.modul];
    TyMap subst;
    vector<std::tuple<string, Pos, TExpr, Pos>> ertekek;
    for (auto& a : args) {
        if (!a.name) throw CompileError(a.value->pos, "a rekord mezőit név szerint add meg: " + full + "(mezo: …)");
        const string& nev = a.name->first;
        const Field* f = nullptr;
        for (auto& ff : g.ast->fields) if (ff.name == nev) { f = &ff; break; }
        if (!f) throw CompileError(a.name->second, "a(z) '" + full + "' rekordnak nincs '" + nev + "' mezője");
        optional<Ty> vart;
        try { vart = pr->resolve_type_p(g.modul, imps, f->ty, subst); } catch (CompileError&) {}
        TExpr v = value_expect(*a.value, vart ? &*vart : nullptr);
        if (auto m = pr->egyesit(f->ty, v.ty, tparams, subst)) throw CompileError(a.value->pos, *m);
        ertekek.emplace_back(nev, a.name->second, std::move(v), a.value->pos);
    }
    for (auto& t : tparams)
        if (!subst.count(t))
            throw CompileError(pos, "a(z) '" + t + "' típusparaméter nem kikövetkeztethető; írd ki a típust, pl. p: " + full + "[int, …] = …");
    vector<Ty> tys;
    for (auto& t : tparams) tys.push_back(subst.at(t));
    RecordId id = pr->rekord_peldany(gi, tys, pos);
    return record_ctor_kesz(id, full, std::move(ertekek), pos);
}

// `Nev.olvas(adat, eltolas)` (bájtsorból vagy BPF-csomagból) és `Nev.meret()`.
TExpr FnChecker::packed_hivas(RecordId rid, const string& nev, const vector<Arg>& args, const string& full, Pos pos) {
    const TRecord rec = program->records[rid];
    Ty rec_ty = Ty::Record(rid, rec.name);
    uint32_t meret = rec.meret();
    string symbol = rec.symbol + ".olvas";
    auto arity = [&](size_t n) {
        if (args.size() != n)
            throw CompileError(pos, "a(z) '" + full + "' " + std::to_string(n) + " argumentumot vár, de " + std::to_string(args.size()) + " kapott");
    };
    if (nev == "meret") { arity(0); return int_expr((int64_t)meret); }
    if (nev == "olvas") {
        arity(2);
        TExpr adat = value_expect(*args[0].value, nullptr);
        TExpr off = value_expect(*args[1].value, &(const Ty&)Ty::Int());
        expect(off, Ty::Int(), args[1].value->pos);
        Ty ty = Ty::hibas(rec_ty);
        if (adat.ty.k == TyK::Bajtok) {
            TExpr r(XK::Call, ty); r.s = symbol; r.args.push_back(std::move(adat)); r.args.push_back(std::move(off));
            return r;
        }
        if (adat.ty.k == TyK::BpfKorny && adat.ty.korny == BpfKorny::Xdp) {
            TExpr r(XK::Bpf, ty); r.bpfop.k = BpfOpK::Olvas; r.bpfop.rid = rid;
            r.args.push_back(std::move(adat)); r.args.push_back(std::move(off));
            return r;
        }
        throw CompileError(args[0].value->pos, "a(z) '" + full + "' bájtsort (bajtok) vagy BPF-csomagot (bpf.Xdp) vár, nem '" + adat.ty.name() + "'");
    }
    throw CompileError(pos, "a packed record függvényei: " + rec.name + ".olvas(adat, eltolas), " + rec.name + ".meret()");
}

// A `bpf` modul függvényei: betöltés (natív kódban) és a kernel segédfüggvényei (BPF-kódban).
TExpr FnChecker::bpf_fn(const string& name, const vector<Arg>& args, const string& full, Pos pos) {
    auto arity = [&](size_t n) {
        if (args.size() != n)
            throw CompileError(pos, "a(z) '" + full + "' " + std::to_string(n) + " argumentumot vár, de " + std::to_string(args.size()) + " kapott");
    };
    BpfOp op;
    if (name == "pid") op.k = BpfOpK::Pid;
    else if (name == "uid") op.k = BpfOpK::Uid;
    else if (name == "ido") op.k = BpfOpK::Ido;
    else if (name == "cpu") op.k = BpfOpK::Cpu;
    else if (name == "veletlen") op.k = BpfOpK::Veletlen;
    else if (name == "levalaszt") {
        arity(1);
        TExpr h = value_expect(*args[0].value, &(const Ty&)Ty::Int());
        expect(h, Ty::Int(), args[0].value->pos);
        return rt_call("bpf_levalaszt", {std::move(h)}, Ty::Void());
    } else if (name == "betolt") {
        if (args.empty() || args.size() > 2)
            throw CompileError(pos, "a bpf.betolt(program, felulet) a BPF-programot és (XDP-nél) a hálózati felület nevét várja");
        const Expr& a0 = *args[0].value;
        const Symbol* sym = nullptr;
        if (a0.kind == EK::Name && !is_variable(a0.s)) sym = module_symbol(a0.s);
        else if (a0.kind == EK::Field) { if (auto m = module_alias(*a0.x)) sym = qualified(*m, a0.s, a0.pos); }
        if (!sym || sym->k != SymK::Function || !sym->fn.bpf)
            throw CompileError(a0.pos, "a bpf.betolt első argumentuma egy @bpf(\"…\") jelölésű függvény neve");
        const string& tipus = *sym->fn.bpf;
        size_t idx = 0;
        bool van = false;
        for (size_t i = 0; i < program->bpf_programok.size(); i++)
            if (program->bpf_programok[i].func == sym->fn.symbol) { idx = i; van = true; break; }
        if (!van) { fprintf(stderr, "nyilvántartott BPF-program\n"); abort(); }
        TExpr felulet;
        if (tipus == "xdp") {
            if (args.size() != 2) throw CompileError(pos, "XDP-programhoz a hálózati felület neve is kell: bpf.betolt(program, \"eth0\")");
            felulet = value_expect(*args[1].value, &(const Ty&)Ty::Str());
            expect(felulet, Ty::Str(), args[1].value->pos);
        } else {
            if (args.size() != 1) {
                string mi = tipus.rfind("sched_ext/", 0) == 0 ? "az ütemezőnek" : "a tracepoint-programnak";
                throw CompileError(pos, mi + " nincs felülete: bpf.betolt(program)");
            }
            felulet = TExpr(XK::Str, Ty::Str());
        }
        return rt_call("bpf_betolt", {int_expr((int64_t)idx), std::move(felulet), int_expr((int64_t)pos.line)}, Ty::hibas(Ty::Int()));
    } else throw CompileError(pos, "ismeretlen függvény: '" + full + "'");
    arity(0);
    TExpr r(XK::Bpf, Ty::Int()); r.bpfop = op;
    return r;
}

// `hiba(uzenet)`: hibaérték; a típusát (T!) a környezet adja.
TExpr FnChecker::make_error(const vector<Arg>& args, Pos pos, const Ty* expected) {
    if (!expected || expected->k != TyK::Fallible)
        throw CompileError(pos, "hiba(...) csak T! típusú helyen használható (pl. return hiba(\"...\") egy -> T! függvényben)");
    Ty hiba_ty = expected->a[1];
    if (args.size() != 1 || args[0].name) throw CompileError(pos, "a hiba(...) egy '" + hiba_ty.name() + "' értéket vár");
    TExpr msg = value_expect(*args[0].value, &hiba_ty);
    expect(msg, hiba_ty, args[0].value->pos);
    return wrap1(XK::MakeErr, *expected, std::move(msg));
}

// Beépített modulok függvényei.
TExpr FnChecker::builtin(const string& module_, const string& name, const vector<Arg>& args, const string& full, Pos pos) {
    if (module_ == "math") return math(name, args, full, pos);
    if (module_ == "gpu") return gpu(name, args, full, pos);
    if (module_ == "bit") return bit(name, args, full, pos);
    if (module_ == "bpf") return bpf_fn(name, args, full, pos);
    if (module_ == "rendszer" && name == "vedett") return vedett(args, full, pos);
    auto check_args = [&](const vector<Ty>& params) {
        if (args.size() != params.size())
            throw CompileError(pos, "a(z) '" + full + "' " + std::to_string(params.size()) + " argumentumot vár, de " + std::to_string(args.size()) + " kapott");
        vector<TExpr> targs;
        for (size_t i = 0; i < args.size(); i++) {
            TExpr v = value_expect(*args[i].value, &params[i]);
            expect(v, params[i], args[i].value->pos);
            targs.push_back(std::move(v));
        }
        return targs;
    };
    if (auto rf = rendszer_fn(module_, name)) {
        vector<TExpr> targs = check_args(rf->params);
        return rt_call(rf->rt, std::move(targs), rf->ret);
    }
    Builtin b; vector<Ty> params; Ty ret;
    auto sl = [](Ty t) { return Ty::List(std::move(t)); };
    const string m = module_ + "." + name;
    if (m == "io.sor") { b = Builtin::IoSor; ret = Ty::Task(Ty::Str()); }
    else if (m == "ido.var") { b = Builtin::IdoVar; params = {Ty::Int()}; ret = Ty::Task(Ty::Void()); }
    else if (m == "ido.utana") { b = Builtin::IdoUtana; params = {Ty::Int(), Ty::Fn({}, Ty::Void())}; ret = Ty::Void(); }
    else if (m == "ido.most") { b = Builtin::IdoMost; ret = Ty::Int(); }
    else if (m == "fajl.olvas") { b = Builtin::FajlOlvas; params = {Ty::Str()}; ret = Ty::Task(Ty::hibas(Ty::Str())); }
    else if (m == "fajl.ir") { b = Builtin::FajlIr; params = {Ty::Str(), Ty::Str()}; ret = Ty::Task(Ty::hibas(Ty::Void())); }
    else if (m == "fajl.letezik") { b = Builtin::FajlLetezik; params = {Ty::Str()}; ret = Ty::Bool(); }
    else if (m == "fajl.olvas_bajtok") { b = Builtin::FajlOlvasBajtok; params = {Ty::Str()}; ret = Ty::Task(Ty::hibas(sl(Ty::Int()))); }
    else if (m == "fajl.ir_bajtok") { b = Builtin::FajlIrBajtok; params = {Ty::Str(), sl(Ty::Int())}; ret = Ty::Task(Ty::hibas(Ty::Void())); }
    else if (m == "io.argumentumok") { b = Builtin::IoArgumentumok; ret = sl(Ty::Str()); }
    else if (m == "io.kilep") { b = Builtin::IoKilep; params = {Ty::Int()}; ret = Ty::Void(); }
    else if (m == "rendszer.indit") { b = Builtin::RendszerIndit; params = {Ty::Str(), sl(Ty::Str())}; ret = Ty::hibas(Ty::Int()); }
    else if (m == "rendszer.fut") { b = Builtin::RendszerFut; params = {Ty::Int()}; ret = Ty::Bool(); }
    else if (m == "rendszer.leallit") { b = Builtin::RendszerLeallit; params = {Ty::Int()}; ret = Ty::Bool(); }
    else if (m == "rendszer.futtat") { b = Builtin::RendszerFuttat; params = {Ty::Str(), sl(Ty::Str())}; ret = Ty::Task(Ty::hibas(Ty::Int())); }
    else if (m == "rendszer.kimenet") { b = Builtin::RendszerKimenet; params = {Ty::Str(), sl(Ty::Str())}; ret = Ty::Task(Ty::hibas(Ty::Str())); }
    else if (m == "ido.mind") {
        if (args.size() != 1) throw CompileError(pos, "a(z) '" + full + "' 1 argumentumot vár");
        TExpr v = value_expect(*args[0].value, nullptr);
        optional<Ty> inner;
        if (v.ty.k == TyK::List && v.ty.a[0].k == TyK::Task && v.ty.a[0].a[0].k != TyK::Void) inner = v.ty.a[0].a[0];
        if (!inner) throw CompileError(args[0].value->pos, "az ido.mind értéket adó feladatok listáját várja ([Task[T]]), nem '" + v.ty.name() + "'");
        TExpr r(XK::Builtin, Ty::Task(Ty::List(*inner))); r.builtin = Builtin::IdoMind; r.args.push_back(std::move(v));
        return r;
    } else throw CompileError(pos, "ismeretlen függvény: '" + full + "'");
    vector<TExpr> targs = check_args(params);
    TExpr r(XK::Builtin, ret); r.builtin = b; r.args = std::move(targs);
    return r;
}

// Felsorolt típusra mutató kifejezés: `Enum` vagy `modul.Enum` (változó nem lehet).
optional<size_t> FnChecker::enum_of(const Expr& e) {
    if (e.kind == EK::Name && !is_variable(e.s)) {
        const Symbol* s = module_symbol(e.s);
        if (s && s->k == SymK::Enum) return s->id;
        return std::nullopt;
    }
    if (e.kind == EK::Field) {
        auto m = module_alias(*e.x);
        if (!m) return std::nullopt;
        const Symbol* s;
        try { s = program->lookup_qualified(*imports, *m, e.s, e.pos); } catch (CompileError&) { return std::nullopt; }
        if (s && s->k == SymK::Enum) return s->id;
    }
    return std::nullopt;
}

// `Enum.Valtozat` vagy `Enum.Valtozat(a, b)` / `Enum.Valtozat(mezo: a)`.
TExpr FnChecker::valtozat_letrehoz(size_t eid, const string& nev, const vector<Arg>& args, Pos pos, bool hivas) {
    const TEnum& en = program->enums[eid];
    size_t idx = en.variants.size();
    for (size_t i = 0; i < en.variants.size(); i++) if (en.variants[i].name == nev) { idx = i; break; }
    if (idx == en.variants.size()) {
        string nevek;
        for (size_t i = 0; i < en.variants.size(); i++) { if (i) nevek += ", "; nevek += en.variants[i].name; }
        throw CompileError(pos, "a(z) '" + en.name + "' típusnak nincs '" + nev + "' változata (változatai: " + nevek + ")");
    }
    RecordId rid = en.variants[idx].rec;
    const auto mezok = en.variants[idx].fields;
    Ty ty = Ty::Enum(eid, en.name);
    if (!hivas && !mezok.empty())
        throw CompileError(pos, "a(z) '" + en.name + "." + nev + "' változatnak " + std::to_string(mezok.size()) + " mezője van: " + en.name + "." + nev + "(…)");
    if (args.size() != mezok.size())
        throw CompileError(pos, "a(z) '" + en.name + "." + nev + "' " + std::to_string(mezok.size()) + " értéket vár, de " + std::to_string(args.size()) + " kapott");
    vector<optional<TExpr>> hely(mezok.size());
    for (size_t i = 0; i < args.size(); i++) {
        auto& a = args[i];
        size_t j = i;
        if (a.name) {
            bool van = false;
            for (size_t k = 0; k < mezok.size(); k++) if (mezok[k].first == a.name->first) { j = k; van = true; break; }
            if (!van) throw CompileError(a.name->second, "a(z) '" + en.name + "." + nev + "' változatnak nincs '" + a.name->first + "' mezője");
        }
        if (hely[j]) throw CompileError(a.value->pos, "a(z) '" + mezok[j].first + "' mező kétszer szerepel");
        TExpr v = value_expect(*a.value, &mezok[j].second);
        expect(v, mezok[j].second, a.value->pos);
        hely[j] = std::move(v);
    }
    TExpr r(XK::Record, ty);
    r.id = rid;
    TExpr cimke(XK::Int, Ty::Int()); cimke.i = (int64_t)idx;
    r.args.push_back(std::move(cimke));
    for (auto& h : hely) r.args.push_back(std::move(*h));
    return r;
}
