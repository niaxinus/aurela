// Típusellenőrző, 4. rész: kifejezések, else, lambda, async-indítás, modulszintű nevek értékként.
#include <cmath>
#include "typeck_int.hpp"

TExpr FnChecker::expr_belso(const Expr& e, const Ty* expected) {
    bool top = top_level;
    top_level = false;
    if ((e.kind == EK::Try || e.kind == EK::Else) && !top)
        throw CompileError(e.pos, "a try / else csak az utasítás legkülső kifejezése lehet (pl. x := try f(), return try f())");
    switch (e.kind) {
        case EK::Int: {
            auto szam = vart_szam(expected);
            if (szam && szam->k == TyK::Fixed) {
                FixInt f = szam->fix;
                __int128 ertek = literal_ertek(e.i);
                if (!f.fits(ertek)) throw tartomany_hiba(e.pos, ertek, f);
                TExpr r(XK::Int, Ty::Fixed(f)); r.i = f.tarolt(ertek); return r;
            }
            TExpr r(XK::Int, Ty::Int()); r.i = e.i; return r;
        }
        case EK::Float: {
            auto szam = vart_szam(expected);
            if (szam && szam->k == TyK::F32) { TExpr r(XK::Float, Ty::F32()); r.f = (double)(float)e.f; return r; }
            TExpr r(XK::Float, Ty::Float()); r.f = e.f; return r;
        }
        case EK::Bool: return bool_lit(e.b);
        case EK::Str: { TExpr r(XK::Str, Ty::Str()); r.s = e.s; return r; }
        case EK::Atom: { TExpr r(XK::Static, Ty::Atom()); r.cv = Box<ConstVal>(ConstVal::Atom(e.s)); return r; }
        case EK::AsyncInditas: return async_inditas(e.b, *e.x, e.list, e.pos);
        case EK::Name: {
            const string& name = e.s;
            if (auto id = resolve_var(name)) return lokal(*id, locals[*id].ty);
            if (imports->aliases.count(name)) throw CompileError(e.pos, "a(z) '" + name + "' modul, nem érték (pl. " + name + ".nev)");
            auto nm = imports->names.find(name);
            if (nm != imports->names.end() && nm->second.builtin)
                if (auto c = builtin_const(nm->second.name, name)) return *c;
            return ertek_szimbolumbol(module_symbol(name), name, e.pos);
        }
        case EK::Field: {
            const Expr& base = *e.x;
            const string& field = e.s;
            if (auto eid = enum_of(base)) return valtozat_letrehoz(*eid, field, {}, e.pos, false);
            if (auto m = module_alias(base)) {
                string full = *m + "." + field;
                auto al = imports->aliases.find(*m);
                if (al != imports->aliases.end() && al->second.builtin) {
                    if (auto c = builtin_const(al->second.name, field)) return *c;
                    throw CompileError(e.pos, "ismeretlen név: '" + full + "'");
                }
                const Symbol* sym = qualified(*m, field, e.pos);
                return ertek_szimbolumbol(sym, full, e.pos);
            }
            TExpr b = value_expect(base, nullptr);
            auto [idx, fty] = field_of(b.ty, field, e.pos);
            TExpr r(XK::Field, fty); r.x = Box<TExpr>(std::move(b)); r.id = idx; return r;
        }
        case EK::Index: {
            const Expr& base = *e.x;
            const Expr& index = *e.y;
            if (auto bm = bpf_map(base)) {
                if (program->bpf_mapok[std::get<0>(*bm)].gyuru) throw CompileError(e.pos, "a gyűrűpuffer nem indexelhető; kuld(rekord) / fogad(ms)");
            }
            if (auto bm = bpf_map(base)) {
                auto& [idx, k, v] = *bm;
                TExpr key = value_expect(index, &k);
                expect(key, k, index.pos);
                return rt_call("bpf_map_olvas", {int_expr((int64_t)idx), std::move(key), int_expr((int64_t)e.pos.line)}, v);
            }
            TExpr b = value_expect(base, nullptr);
            if (b.ty.k == TyK::Map) {
                Ty k = b.ty.a[0], v = b.ty.a[1];
                TExpr key = value_expect(index, &k);
                expect(key, k, index.pos);
                TExpr r(XK::MapGet, v); r.x = Box<TExpr>(std::move(b)); r.y = Box<TExpr>(std::move(key)); r.line = e.pos.line; return r;
            }
            if (b.ty.k == TyK::Bajtok) {
                TExpr i = value_expect(index, &(const Ty&)Ty::Int());
                expect(i, Ty::Int(), index.pos);
                return rt_call("bajtok_at", {std::move(b), std::move(i), int_expr((int64_t)e.pos.line)}, u8_ty());
            }
            if (b.ty.k == TyK::Str) {
                // string indexelése: az i-edik karakter (UTF-8 helyesen)
                TExpr i = value_expect(index, &(const Ty&)Ty::Int());
                expect(i, Ty::Int(), index.pos);
                return rt_call("str_at", {std::move(b), std::move(i), int_expr((int64_t)e.pos.line)}, Ty::Str());
            }
            if (b.ty.k != TyK::List) throw CompileError(e.pos, "'" + b.ty.name() + "' nem indexelhető");
            Ty elem = b.ty.a[0];
            TExpr i = value_expect(index, &(const Ty&)Ty::Int());
            expect(i, Ty::Int(), index.pos);
            TExpr r(XK::Index, elem); r.x = Box<TExpr>(std::move(b)); r.y = Box<TExpr>(std::move(i)); r.line = e.pos.line; return r;
        }
        case EK::Tuple: {
            const vector<Expr>& items = e.list;
            optional<vector<Ty>> vart;
            if (expected && expected->k == TyK::Tuple && expected->a.size() == items.size()) vart = expected->a;
            else if (expected && expected->k == TyK::Fallible && expected->a[0].k == TyK::Tuple && expected->a[0].a.size() == items.size()) vart = expected->a[0].a;
            vector<TExpr> tagok;
            for (size_t i = 0; i < items.size(); i++) tagok.push_back(value_expect(items[i], vart ? &(*vart)[i] : nullptr));
            vector<Ty> tys;
            for (auto& t : tagok) tys.push_back(t.ty);
            TExpr r(XK::Tuple, Ty::Tuple(std::move(tys)));
            r.args = std::move(tagok);
            return r;
        }
        case EK::List: {
            optional<Ty> elem_ty;
            if (expected && expected->k == TyK::List) elem_ty = expected->a[0];
            vector<TExpr> titems;
            for (auto& item : e.list) {
                TExpr v = value_expect(item, elem_ty ? &*elem_ty : nullptr);
                if (elem_ty) expect(v, *elem_ty, item.pos); else elem_ty = v.ty;
                titems.push_back(std::move(v));
            }
            if (!elem_ty) throw CompileError(e.pos, "az üres lista elemtípusa nem kikövetkeztethető; írd ki, pl. xs: [int] = []");
            TExpr r(XK::List, Ty::List(*elem_ty));
            r.args = std::move(titems);
            return r;
        }
        case EK::Map: {
            optional<Ty> kt, vt;
            if (expected && expected->k == TyK::Map) { kt = expected->a[0]; vt = expected->a[1]; }
            vector<std::pair<TExpr, TExpr>> tentries;
            for (auto& [k, v] : e.map) {
                TExpr kv = value_expect(k, kt ? &*kt : nullptr);
                if (kt) expect(kv, *kt, k.pos);
                else {
                    TyK kk = kv.ty.k;
                    if (!(kk == TyK::Int || kk == TyK::Str || kk == TyK::Bool || kk == TyK::Fixed || kk == TyK::Atom))
                        throw CompileError(k.pos, "a szótár kulcsa egész szám, string, bool vagy atom lehet, nem '" + kv.ty.name() + "'");
                    kt = kv.ty;
                }
                TExpr vv = value_expect(v, vt ? &*vt : nullptr);
                if (vt) expect(vv, *vt, v.pos); else vt = vv.ty;
                tentries.emplace_back(std::move(kv), std::move(vv));
            }
            if (!kt || !vt) throw CompileError(e.pos, "az üres szótár típusa nem kikövetkeztethető; írd ki, pl. m: {string: int} = {}");
            TExpr r(XK::Map, Ty::Map(*kt, *vt));
            r.pairs = std::move(tentries);
            return r;
        }
        case EK::Unary: {
            UnOp op = e.unop;
            const Expr& inner = *e.x;
            optional<Ty> szam = op == UnOp::Neg ? vart_szam(expected) : std::nullopt;
            // negatív literál a várt fix típusban: -128 egy i8
            if (szam && szam->k == TyK::Fixed && inner.kind == EK::Int) {
                FixInt f = szam->fix;
                __int128 ertek = -literal_ertek(inner.i);
                if (!f.fits(ertek)) throw tartomany_hiba(e.pos, ertek, f);
                TExpr r(XK::Int, Ty::Fixed(f)); r.i = f.tarolt(ertek); return r;
            }
            TExpr v = value_expect(inner, szam ? &*szam : nullptr);
            if (op == UnOp::Neg && v.ty.k == TyK::Fixed) {
                FixInt f = v.ty.fix;
                if (!f.is_signed) throw CompileError(e.pos, "előjel nélküli típus ('" + f.name() + "') nem negálható");
                // -x = 0 - x, a túlcsordulás-ellenőrzéssel együtt (-(-128) nem fér el i8-ban)
                TExpr nulla(XK::Int, v.ty); nulla.i = 0;
                Ty ty = v.ty;
                return binop_expr(BinOp::Sub, std::move(nulla), std::move(v), ty, e.pos.line);
            }
            bool ok = op == UnOp::Neg ? (v.ty.k == TyK::Int || v.ty.k == TyK::Float || v.ty.k == TyK::F32) : v.ty == Ty::Bool();
            if (!ok) throw CompileError(e.pos, string("a(z) '") + (op == UnOp::Neg ? "-" : "not") + "' nem alkalmazható '" + v.ty.name() + "' típusra");
            Ty ty = v.ty;
            TExpr r(XK::Unary, ty); r.unop = op; r.x = Box<TExpr>(std::move(v)); return r;
        }
        case EK::Binary: {
            BinOp op = e.binop;
            const Expr& l = *e.x;
            const Expr& r = *e.y;
            bool aritm = op == BinOp::Add || op == BinOp::Sub || op == BinOp::Mul || op == BinOp::Div || op == BinOp::Mod ||
                         op == BinOp::WrapAdd || op == BinOp::WrapSub || op == BinOp::WrapMul;
            optional<Ty> vart = aritm ? vart_szam(expected) : std::nullopt;
            TExpr lv, rv;
            if (szam_literal(l) && !szam_literal(r)) {
                // `1 + x`: a literál az x típusát kapja (x: u8 → 1 is u8)
                rv = value_expect(r, vart ? &*vart : nullptr);
                Ty rt = rv.ty;
                lv = value_expect(l, &rt);
            } else {
                lv = value_expect(l, vart ? &*vart : nullptr);
                Ty lt = lv.ty;
                rv = value_expect(r, &lt);
            }
            auto ty = binary_type(op, lv.ty, rv.ty);
            if (!ty) {
                const Ty &a = lv.ty, &b = rv.ty;
                string hint;
                if ((a.k == TyK::Int && b.k == TyK::Float) || (a.k == TyK::Float && b.k == TyK::Int))
                    hint = " – int és float nem keverhető, használd a float(...) vagy int(...) átváltást";
                else if (a != b && szamtipus(a) && szamtipus(b))
                    hint = " – különböző számtípusok nem keverhetők; átváltás kiírva: u8(x), int(x), f32(x) …";
                else if (op == BinOp::WrapAdd || op == BinOp::WrapSub || op == BinOp::WrapMul)
                    hint = " – a körbeforduló művelet egész típusokra való (int, u8 … u64, i8 … i32)";
                else if (a.k == TyK::Str || b.k == TyK::Str)
                    hint = " – szöveggé alakítás: string(x)";
                throw CompileError(e.pos, string("a(z) '") + op_symbol(op) + "' nem alkalmazható '" + a.name() + "' és '" + b.name() + "' típusra" + hint);
            }
            return binop_expr(op, std::move(lv), std::move(rv), *ty, e.pos.line);
        }
        case EK::Call: return call(*e.x, e.args, e.pos, expected);
        case EK::Try: {
            const Expr& inner = *e.x;
            TExpr v = value_expect(inner, nullptr);
            if (v.ty.k != TyK::Fallible)
                throw CompileError(inner.pos, "a try hibát adható (T!) értéket vár, de ez '" + v.ty.name() + "'");
            Ty result = v.ty.a[0], hiba_ty = v.ty.a[1];
            bool in_main;
            if (ret && ret->k == TyK::Fallible) {
                const Ty& sajat = ret->a[1];
                if (sajat != hiba_ty)
                    throw CompileError(e.pos, "a try nem adhat tovább '" + hiba_ty.name() + "' hibát egy '" + sajat.name() + "' hibát adó függvényből; alakítsd át: … else e => return hiba(…)");
                in_main = false;
            } else if (is_main) in_main = true;
            else throw CompileError(e.pos, "a try csak T! visszatérési típusú függvényben (vagy a main-ben) használható; helyben: ... else e => ...");
            TExpr r(XK::Try, result); r.x = Box<TExpr>(std::move(v)); r.b = in_main; r.line = e.pos.line; return r;
        }
        case EK::Else: return else_expr(*e.x, e.err, e.handler, e.pos, false);
        case EK::Lambda: return lambda(e.params, e.handler, e.b, expected, e.pos);
        case EK::Await: {
            if (!can_await) throw CompileError(e.pos, "await csak 'async fn' függvényben és a main-ben használható (lambdában nem)");
            const Expr& inner = *e.x;
            TExpr v = value_expect(inner, nullptr);
            if (v.ty.k != TyK::Task) throw CompileError(inner.pos, "await feladatot (Task) vár, de ez '" + v.ty.name() + "'");
            Ty result = v.ty.a[0];
            return wrap1(XK::Await, result, std::move(v));
        }
    }
    throw CompileError(e.pos, "ismeretlen kifejezés");
}

// `kif else e => kezelo`: a hiba helyben kezelése. `discard`: utasításként áll.
TExpr FnChecker::else_expr(const Expr& value, const optional<NevPos>& err, const LambdaBody& handler, Pos pos, bool discard) {
    TExpr v = value_expect(value, nullptr);
    if (v.ty.k != TyK::Fallible)
        throw CompileError(value.pos, "az else hibát adható (T!) értéket vár, de ez '" + v.ty.name() + "'");
    Ty hiba_ty = v.ty.a[1];
    Ty result = discard ? Ty::Void() : v.ty.a[0];
    scopes.emplace_back();
    optional<LocalId> err_local;
    ElseHandler h;
    try {
        if (err) err_local = declare(err->first, hiba_ty, err->second);
        if (!handler.is_block) {
            const Expr& he = *handler.expr;
            h.block = false;
            if (result.k == TyK::Void) h.expr = Box<TExpr>(expr(he, nullptr));
            else {
                TExpr hv = value_expect(he, &result);
                expect(hv, result, he.pos);
                h.expr = Box<TExpr>(std::move(hv));
            }
        } else {
            const vector<Stmt>& stmts = handler.block;
            h.block = true;
            if (result.k == TyK::Void || diverges(stmts)) {
                h.stmts = block(stmts);
            } else if (!stmts.empty() && stmts.back().kind == SK::Expr) {
                // az utolsó sor a tartalékérték
                const Expr& last = *stmts.back().value;
                scopes.emplace_back();
                try {
                    for (size_t i = 0; i + 1 < stmts.size(); i++) h.stmts.push_back(statement(stmts[i]));
                    TExpr lv = value_expect(last, &result);
                    expect(lv, result, last.pos);
                    h.last = Box<TExpr>(std::move(lv));
                } catch (...) { scopes.pop_back(); throw; }
                scopes.pop_back();
            } else {
                throw CompileError(pos, "az else-blokk utolsó sora legyen a tartalékérték, vagy végződjön return / break / continue utasítással");
            }
        }
    } catch (...) { scopes.pop_back(); throw; }
    scopes.pop_back();
    TExpr r(XK::Else, result);
    r.x = Box<TExpr>(std::move(v));
    r.err_local = err_local;
    r.handler = std::move(h);
    return r;
}

// Lambda ellenőrzése külön függvényként; a használt külső változókat elkapja.
TExpr FnChecker::lambda(const vector<LambdaParam>& params, const LambdaBody& body, bool is_async, const Ty* expected, Pos pos) {
    if (const_ctx) throw CompileError(pos, "konstans kifejezésben lambda nem állhat");
    optional<vector<Ty>> exp_params;
    optional<Ty> exp_ret;
    if (expected && expected->k == TyK::Fn) { exp_params = expected->a; exp_ret = expected->ret(); }
    if (exp_params && exp_params->size() != params.size())
        throw CompileError(pos, "a lambdának " + std::to_string(params.size()) + " paramétere van, de itt " + std::to_string(exp_params->size()) + " paraméterű függvény kell");

    // a külső függvényben látható változók elkaphatók
    TyMap outer_ = outer;
    for (auto& scope : scopes) for (auto& [name, id] : scope) outer_[name] = locals[id].ty;
    string symbol_ = symbol + ".lambda" + std::to_string(lambdas.size());
    // async lambdánál a várt visszatérési típus Task[T]: a törzs T-t ad vissza
    if (is_async) {
        if (exp_ret && exp_ret->k == TyK::Task) exp_ret = exp_ret->a[0];
        else exp_ret = std::nullopt;
    }
    optional<Ty> ret_ = exp_ret;
    if (ret_ && ret_->k == TyK::Unknown) ret_ = std::nullopt;
    FnChecker child(program, module, imports, symbol_, ret_, false);
    child.outer = std::move(outer_);
    child.can_await = is_async;
    child.tp = tp;

    vector<LocalId> param_ids;
    vector<Ty> param_tys;
    for (size_t i = 0; i < params.size(); i++) {
        auto& p = params[i];
        const Ty* exp = exp_params ? &(*exp_params)[i] : nullptr;
        Ty ty;
        if (p.ty) {
            ty = program->resolve_type_p(module, *imports, *p.ty, tp);
            if (exp && exp->k != TyK::Unknown && *exp != ty)
                throw CompileError(p.pos, "a(z) '" + p.name + "' paraméter típusa itt '" + exp->name() + "' kell legyen");
        } else if (exp && exp->k != TyK::Unknown) ty = *exp;
        else throw CompileError(p.pos, "a(z) '" + p.name + "' paraméter típusa nem kikövetkeztethető; írd ki: (" + p.name + ": típus) => ...");
        param_ids.push_back(child.declare(p.name, ty, p.pos));
        param_tys.push_back(std::move(ty));
    }

    vector<TStmt> tbody;
    if (!body.is_block) {
        const Expr& e = *body.expr;
        if (child.ret && child.ret->k == TyK::Void) {
            // nincs visszatérési érték: a kifejezés értéke eldobódik
            TStmt s; s.kind = TSK::Expr; s.e = Box<TExpr>(child.expr(e, nullptr));
            tbody.push_back(std::move(s));
        } else if (child.ret) {
            Ty r = *child.ret;
            child.top_level = true;
            TExpr v = child.value_expect(e, &r);
            expect(v, r, e.pos);
            TStmt s; s.kind = TSK::Return; s.has_e = true; s.e = Box<TExpr>(std::move(v));
            tbody.push_back(std::move(s));
        } else {
            TExpr v = child.expr(e, nullptr);
            child.ret = v.ty;
            TStmt s;
            if (v.ty.k == TyK::Void) { s.kind = TSK::Expr; s.e = Box<TExpr>(std::move(v)); }
            else { s.kind = TSK::Return; s.has_e = true; s.e = Box<TExpr>(std::move(v)); }
            tbody.push_back(std::move(s));
        }
    } else {
        tbody = child.block(body.block);
        Ty crt = child.ret_ty();
        bool fallible_void = crt.k == TyK::Fallible && crt.a[0].k == TyK::Void;
        if (crt.k != TyK::Void && !fallible_void && !always_returns(body.block))
            throw CompileError(pos, "a lambda nem minden ágon ad vissza értéket");
        if (fallible_void) tbody.push_back(ok_return(child.ret_ty()));
    }
    Ty rt = child.ret_ty();

    // az elkapott változók értéke a külső függvényben (szükség esetén ott is elkapva)
    auto gyujt = [&]() {
        vector<TExpr> caps;
        for (auto& c : child.captures) {
            auto id = resolve_var(c.first);
            if (!id) { fprintf(stderr, "az elkapott változónak láthatónak kell lennie\n"); abort(); }
            caps.push_back(lokal(*id, locals[*id].ty));
        }
        return caps;
    };
    vector<TExpr> capt = gyujt();
    vector<LocalId> env;
    for (auto& c : child.captures) env.push_back(c.second);
    if (is_async) {
        // a törzs egy belső async függvény; a closure ezt indítja el, és a feladatot adja vissza
        string belso = symbol_ + ".async";
        FnKep k = std::move(child.kep);
        k.felvesz(Kepesseg(KK::Async), pos);
        program->kepessegek[belso] = std::move(k);
        for (auto& l : child.lambdas) lambdas.push_back(std::move(l));
        vector<LocalId> belso_params = env;
        belso_params.insert(belso_params.end(), param_ids.begin(), param_ids.end());
        vector<Local> locs;
        vector<TExpr> args;
        for (LocalId id : belso_params) {
            Local l = child.locals[id];
            args.push_back(lokal(locs.size(), l.ty));
            locs.push_back(std::move(l));
        }
        vector<LocalId> kulso_env, kulso_params;
        for (size_t i = 0; i < env.size(); i++) kulso_env.push_back(i);
        for (size_t i = env.size(); i < locs.size(); i++) kulso_params.push_back(i);
        TFunction bf;
        bf.symbol = belso; bf.params = belso_params; bf.locals = std::move(child.locals); bf.ret = rt; bf.body = std::move(tbody); bf.is_async = true;
        lambdas.push_back(std::move(bf));
        Ty task_ty = Ty::Task(rt);
        TExpr inditas(XK::Spawn, task_ty);
        inditas.s = belso; inditas.args = std::move(args); inditas.b = false;
        FnKep kulso_kep(module);
        kulso_kep.felvesz(Kepesseg(KK::Async), pos);
        program->kepessegek[symbol_] = std::move(kulso_kep);
        TFunction kf;
        kf.symbol = symbol_; kf.params = std::move(kulso_params); kf.locals = std::move(locs); kf.ret = task_ty;
        { TStmt s; s.kind = TSK::Return; s.has_e = true; s.e = Box<TExpr>(std::move(inditas)); kf.body.push_back(std::move(s)); }
        kf.env = std::move(kulso_env);
        lambdas.push_back(std::move(kf));
        TExpr c(XK::Closure, Ty::Fn(param_tys, task_ty));
        c.s = symbol_; c.args = gyujt();
        return c;
    }
    program->kepessegek[symbol_] = std::move(child.kep);
    for (auto& l : child.lambdas) lambdas.push_back(std::move(l));
    TFunction f;
    f.symbol = symbol_; f.params = param_ids; f.locals = std::move(child.locals); f.ret = rt; f.body = std::move(tbody); f.env = std::move(env);
    lambdas.push_back(std::move(f));
    TExpr c(XK::Closure, Ty::Fn(param_tys, rt));
    c.s = symbol_; c.args = std::move(capt);
    return c;
}

// `async(f, a, b)` / `async(:halasztott, f, a)` (3.5, `std::async`)
TExpr FnChecker::async_inditas(bool halasztott, const Expr& func, const vector<Expr>& args, Pos pos) {
    vector<TExpr> targs;
    for (auto& a : args) { top_level = false; targs.push_back(value_expect(a, nullptr)); }
    vector<Ty> aty;
    for (auto& a : targs) aty.push_back(a.ty);
    Ty vart = Ty::Fn(aty, Ty::Unknown());
    top_level = false;
    TExpr fv = value_expect(func, &vart);
    if (fv.ty.k != TyK::Fn)
        throw CompileError(func.pos, "az async(…) első argumentuma (az indítási mód után) függvény kell legyen, nem '" + fv.ty.name() + "'");
    vector<Ty> params = fv.ty.a;
    Ty ret_t = fv.ty.ret();
    if (params.size() != targs.size())
        throw CompileError(pos, "a függvény " + std::to_string(params.size()) + " argumentumot vár, de az async(…) " + std::to_string(targs.size()) + " argumentumot ad át");
    for (size_t i = 0; i < targs.size(); i++) expect(targs[i], params[i], args[i].pos);
    // async függvény (értékként: Task-ot adó closure): a burkoló megvárja
    Ty eredmeny; bool async_fv;
    if (ret_t.k == TyK::Task) { eredmeny = ret_t.a[0]; async_fv = true; } else { eredmeny = ret_t; async_fv = false; }
    string belso = symbol + ".inditas" + std::to_string(lambdas.size());
    vector<Local> locs{Local{"#f", fv.ty}};
    for (size_t i = 0; i < params.size(); i++) locs.push_back(Local{"#a" + std::to_string(i), params[i]});
    TExpr hivas(XK::CallValue, async_fv ? Ty::Task(eredmeny) : eredmeny);
    hivas.x = Box<TExpr>(lokal(0, fv.ty));
    for (size_t i = 1; i < locs.size(); i++) hivas.args.push_back(lokal(i, locs[i].ty));
    if (async_fv) hivas = wrap1(XK::Await, eredmeny, std::move(hivas));
    TStmt st;
    if (eredmeny.k == TyK::Void) { st.kind = TSK::Expr; st.e = Box<TExpr>(std::move(hivas)); }
    else { st.kind = TSK::Return; st.has_e = true; st.e = Box<TExpr>(std::move(hivas)); }
    FnKep kp(module);
    kp.felvesz(Kepesseg(KK::Async), pos);
    kp.felvesz(Kepesseg(KK::FuggvenyErtek), pos);
    program->kepessegek[belso] = std::move(kp);
    TFunction f;
    f.symbol = belso;
    for (size_t i = 0; i < locs.size(); i++) f.params.push_back(i);
    f.locals = std::move(locs); f.ret = eredmeny; f.is_async = true;
    f.body.push_back(std::move(st));
    lambdas.push_back(std::move(f));
    TExpr sp(XK::Spawn, Ty::Task(eredmeny));
    sp.s = belso; sp.b = halasztott;
    sp.args.push_back(std::move(fv));
    for (auto& a : targs) sp.args.push_back(std::move(a));
    return sp;
}

// Modulszintű név értékként; az async függvényből indító closure lesz (a hívása Task-ot ad).
TExpr FnChecker::ertek_szimbolumbol(const Symbol* sym, const string& full, Pos pos) {
    if (!sym || sym->k != SymK::Function) return symbol_value(sym, full, pos);
    const FnInfo& f = sym->fn;
    if (!f.is_async || f.kulso || f.bpf || f.is_entry_main) return symbol_value(sym, full, pos);
    string symbol_ = symbol + ".lambda" + std::to_string(lambdas.size());
    vector<Local> locs;
    for (size_t i = 0; i < f.params.size(); i++) locs.push_back(Local{"#p" + std::to_string(i), f.params[i]});
    Ty task_ty = Ty::Task(f.ret);
    TExpr inditas(XK::Spawn, task_ty);
    inditas.s = f.symbol;
    for (size_t i = 0; i < locs.size(); i++) inditas.args.push_back(lokal(i, locs[i].ty));
    FnKep kp(module);
    kp.felvesz(Kepesseg(KK::Async), pos);
    program->kepessegek[symbol_] = std::move(kp);
    TFunction lf;
    lf.symbol = symbol_;
    for (size_t i = 0; i < locs.size(); i++) lf.params.push_back(i);
    lf.locals = std::move(locs); lf.ret = task_ty;
    { TStmt s; s.kind = TSK::Return; s.has_e = true; s.e = Box<TExpr>(std::move(inditas)); lf.body.push_back(std::move(s)); }
    lf.env = vector<LocalId>{};
    lambdas.push_back(std::move(lf));
    TExpr c(XK::Closure, Ty::Fn(f.params, task_ty));
    c.s = symbol_;
    return c;
}

// Modulszintű név értékként: konstans vagy modulváltozó.
TExpr FnChecker::symbol_value(const Symbol* sym, const string& full, Pos pos) {
    if (!sym) {
        string hint = const_ctx ? " (konstans csak a definíciója után használható)" : "";
        throw CompileError(pos, "ismeretlen név: '" + full + "'" + hint);
    }
    switch (sym->k) {
        case SymK::Enum: throw CompileError(pos, "a(z) '" + full + "' felsorolt típus; egy változata: " + full + ".Valtozat");
        case SymK::Const: return sym->value.to_expr();
        case SymK::Global: {
            if (program->bpf_map_of.count(sym->id)) throw CompileError(pos, bpf_map_hiba(full));
            if (const_ctx) throw CompileError(pos, "a(z) '" + full + "' modulváltozó, nem használható konstans kifejezésben");
            TExpr r(XK::Global, sym->ty); r.id = sym->id; return r;
        }
        case SymK::Function: {
            const FnInfo& f = sym->fn;
            if (f.is_entry_main) throw CompileError(pos, "a 'main' függvény nem használható értékként");
            if (f.kulso) throw CompileError(pos, "extern függvény nem használható értékként; csomagold lambdába, pl. x => " + full + "(x)");
            if (f.bpf) throw CompileError(pos, "a(z) '" + full + "' BPF-program: értékként csak a bpf.betolt(" + full + ", …) kaphatja meg");
            if (f.is_async) throw CompileError(pos, "async függvény még nem használható értékként; csomagold lambdába, pl. x => " + full + "(x)");
            TExpr r(XK::FnRef, Ty::Fn(f.params, f.ret)); r.s = f.symbol; return r;
        }
        case SymK::Record: case SymK::GenRecord:
            throw CompileError(pos, "a(z) '" + full + "' rekordtípus; létrehozás: " + full + "(mezo: ...)");
        case SymK::GenFn:
            throw CompileError(pos, "a(z) '" + full + "' generikus függvény: értékként egy lambdába csomagolva adható át, pl. x => " + full + "(x)");
    }
    throw CompileError(pos, "ismeretlen név: '" + full + "'");
}
