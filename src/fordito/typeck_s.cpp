// Típusellenőrző, 3. rész: a FnChecker váza, nevek, utasítások, írható helyek.
#include "typeck_int.hpp"

FnChecker::FnChecker(Checker* program_, size_t module_, const Imports* imports_, string symbol_, optional<Ty> ret_, bool const_ctx_)
    : program(program_), module(module_), imports(imports_), symbol(std::move(symbol_)), ret(std::move(ret_)),
      const_ctx(const_ctx_), kep(module_) {
    scopes.emplace_back();
}

// Egy kifejezés képességeinek és hívásainak feljegyzése (a forrás helyével).
void FnChecker::feljegyez(const TExpr& e, Pos pos) {
    if (const_ctx) return;
    for (auto& k : kep_kifejezes(e, [&](RecordId id) { return program->records[id].packed; })) kep.felvesz(k, pos);
    if (e.kind == XK::Call) kep.hiv(e.s, pos);
    else if (e.kind == XK::Closure || e.kind == XK::FnRef) kep.hiv(e.s, pos);
}

// Ha `e` egy BPF-mapként élő modulváltozó neve: a map sorszáma, kulcs- és értéktípusa.
optional<std::tuple<size_t, Ty, Ty>> FnChecker::bpf_map(const Expr& e) {
    if (e.kind != EK::Name) return std::nullopt;
    if (is_variable(e.s)) return std::nullopt;
    auto& syms = program->infos[module].symbols;
    auto it = syms.find(e.s);
    if (it == syms.end() || it->second.k != SymK::Global) return std::nullopt;
    auto m = program->bpf_map_of.find(it->second.id);
    if (m == program->bpf_map_of.end()) return std::nullopt;
    auto& bm = program->bpf_mapok[m->second];
    return std::make_tuple(m->second, bm.kulcs, bm.ertek);
}

// Packed recordra mutató kifejezés: `Nev` vagy `modul.Nev`.
optional<RecordId> FnChecker::packed_of(const Expr& e) {
    const Symbol* sym = nullptr;
    if (e.kind == EK::Name && !is_variable(e.s)) sym = module_symbol(e.s);
    else if (e.kind == EK::Field) {
        auto m = module_alias(*e.x);
        if (!m) return std::nullopt;
        try { sym = program->lookup_qualified(*imports, *m, e.s, e.pos); } catch (CompileError&) { return std::nullopt; }
    }
    if (sym && sym->k == SymK::Record && program->records[sym->id].packed) return sym->id;
    return std::nullopt;
}

// Rejtett (forrásból nem elérhető) helyi változó, pl. a for ciklus számlálója.
LocalId FnChecker::hidden_local(const string& name, Ty ty) {
    LocalId id = locals.size();
    locals.push_back(Local{"#" + name, std::move(ty)});
    return id;
}

// `for` ciklus átírása `while` ciklusra rejtett számlálóval.
vector<TStmt> FnChecker::for_loop(const vector<NevPos>& vars, const Expr& iter, const Expr* range_end, const vector<Stmt>& body, Pos pos) {
    auto incr = [&](LocalId id) {
        return store_local(id, Ty::Int(), binop_expr(BinOp::Add, lokal(id, Ty::Int()), int_expr(1), Ty::Int()));
    };
    auto less = [&](TExpr a, TExpr b) { return binop_expr(BinOp::Lt, std::move(a), std::move(b), Ty::Bool()); };

    vector<TStmt> out;
    TExpr start = value_expect(iter, nullptr);
    if (start.ty.k == TyK::Bajtok && !range_end) {
        // bájtsor: az elemein (u8) megy végig
        start = rt_call("bajtok_lista", {std::move(start)}, Ty::List(u8_ty()));
    }
    if (start.ty.k == TyK::Str && !range_end) {
        // string: a karakterein megy végig
        start = rt_call("str_chars_list", {std::move(start)}, Ty::List(Ty::Str()));
    }
    if (start.ty.k == TyK::Csatorna && !range_end) {
        Ty elem = start.ty.a[0];
        return csatorna_ciklus(vars, std::move(start), elem, body, pos);
    }
    scopes.emplace_back();
    vector<TStmt> prologue;
    TExpr cond;
    if (range_end) {
        // for i in a..b
        expect(start, Ty::Int(), iter.pos);
        TExpr end = value_expect(*range_end, &(const Ty&)Ty::Int());
        expect(end, Ty::Int(), range_end->pos);
        bool konst = true;
        try { fold(end); } catch (StrHiba&) { konst = false; }
        if (!konst) kep.felvesz(Kepesseg(KK::NemKorlatosCiklus, "for a..b, ahol b nem fordításkor ismert"), range_end->pos);
        if (vars.size() != 1) throw CompileError(pos, "tartományon egy ciklusváltozó lehet: for i in a..b");
        LocalId k = hidden_local("k", Ty::Int());
        LocalId veg = hidden_local("veg", Ty::Int());
        out.push_back(store_local(k, Ty::Int(), std::move(start)));
        out.push_back(store_local(veg, Ty::Int(), std::move(end)));
        cond = less(lokal(k, Ty::Int()), lokal(veg, Ty::Int()));
        LocalId var = declare(vars[0].first, Ty::Int(), vars[0].second);
        prologue.push_back(store_local(var, Ty::Int(), lokal(k, Ty::Int())));
        prologue.push_back(incr(k));
    } else {
        // szótár: a kulcsain megy végig (két változónál a kulcs mellett az érték is)
        struct MapInfo { LocalId szotar; Ty map_ty; Ty vty; };
        optional<MapInfo> map_info;
        if (start.ty.k == TyK::Map) {
            Ty map_ty = start.ty;
            LocalId szotar = hidden_local("szotar", map_ty);
            out.push_back(store_local(szotar, map_ty, std::move(start)));
            Ty kt = map_ty.a[0], vt = map_ty.a[1];
            start = rt_call("map_keys", {lokal(szotar, map_ty)}, Ty::List(kt));
            map_info = MapInfo{szotar, map_ty, vt};
        }
        if (start.ty.k != TyK::List)
            throw CompileError(iter.pos, "a for ciklus listán, szövegen, szótáron vagy tartományon (a..b) fut, nem '" + start.ty.name() + "' típuson");
        Ty elem = start.ty.a[0];
        // for x in xs  /  for i, x in xs  /  for k, v in szotar
        Ty list_ty = start.ty;
        LocalId lista = hidden_local("lista", list_ty);
        LocalId i = hidden_local("i", Ty::Int());
        out.push_back(store_local(lista, list_ty, std::move(start)));
        out.push_back(store_local(i, Ty::Int(), int_expr(0)));
        cond = less(lokal(i, Ty::Int()), wrap1(XK::Len, Ty::Int(), lokal(lista, list_ty)));
        const NevPos* index_var = nullptr; const NevPos* elem_var = nullptr; const NevPos* value_var = nullptr;
        if (vars.size() == 1) elem_var = &vars[0];
        else if (map_info) { elem_var = &vars[0]; value_var = &vars[1]; }
        else { index_var = &vars[0]; elem_var = &vars[1]; }
        if (index_var) {
            LocalId id = declare(index_var->first, Ty::Int(), index_var->second);
            prologue.push_back(store_local(id, Ty::Int(), lokal(i, Ty::Int())));
        }
        LocalId x = declare(elem_var->first, elem, elem_var->second);
        TExpr item(XK::Index, elem);
        item.x = Box<TExpr>(lokal(lista, list_ty)); item.y = Box<TExpr>(lokal(i, Ty::Int())); item.line = pos.line;
        prologue.push_back(store_local(x, elem, std::move(item)));
        if (value_var && map_info) {
            LocalId id = declare(value_var->first, map_info->vty, value_var->second);
            TExpr get(XK::MapGet, map_info->vty);
            get.x = Box<TExpr>(lokal(map_info->szotar, map_info->map_ty)); get.y = Box<TExpr>(lokal(x, elem)); get.line = pos.line;
            prologue.push_back(store_local(id, map_info->vty, std::move(get)));
        }
        prologue.push_back(incr(i));
    }
    loop_depth++;
    vector<TStmt> b;
    try { b = block(body); } catch (...) { loop_depth--; scopes.pop_back(); throw; }
    loop_depth--;
    scopes.pop_back();
    for (auto& s : b) prologue.push_back(std::move(s));
    TStmt w; w.kind = TSK::While; w.e = Box<TExpr>(std::move(cond)); w.body = std::move(prologue);
    out.push_back(std::move(w));
    return out;
}

// `for x in cs`: `while true { x := await cs.fogad() else => break; … }`
vector<TStmt> FnChecker::csatorna_ciklus(const vector<NevPos>& vars, TExpr cs, const Ty& elem, const vector<Stmt>& body, Pos pos) {
    if (!can_await) throw CompileError(pos, "a csatornán futó for ciklus await-tel vár: csak 'async fn' függvényben és a main-ben állhat");
    if (vars.size() != 1) throw CompileError(pos, "csatornán egy ciklusváltozó lehet: for x in cs");
    Ty cs_ty = cs.ty;
    LocalId tarolo = hidden_local("csatorna", cs_ty);
    vector<TStmt> out;
    out.push_back(store_local(tarolo, cs_ty, std::move(cs)));
    scopes.emplace_back();
    LocalId x = declare(vars[0].first, elem, vars[0].second);
    TExpr fogad = rt_call("csatorna_fogad", {lokal(tarolo, cs_ty)}, Ty::Task(Ty::hibas(elem)));
    TExpr ertek = wrap1(XK::Await, Ty::hibas(elem), std::move(fogad));
    TExpr kovetkezo(XK::Else, elem);
    kovetkezo.x = Box<TExpr>(std::move(ertek));
    kovetkezo.handler.block = true;
    { TStmt br; br.kind = TSK::Break; kovetkezo.handler.stmts.push_back(std::move(br)); }
    vector<TStmt> torzs;
    torzs.push_back(store_local(x, elem, std::move(kovetkezo)));
    loop_depth++;
    vector<TStmt> b;
    try { b = block(body); } catch (...) { loop_depth--; scopes.pop_back(); throw; }
    loop_depth--;
    scopes.pop_back();
    for (auto& s : b) torzs.push_back(std::move(s));
    kep.felvesz(Kepesseg(KK::Async), pos);
    TStmt w; w.kind = TSK::While; w.e = Box<TExpr>(bool_lit(true)); w.body = std::move(torzs);
    out.push_back(std::move(w));
    return out;
}

Ty FnChecker::ret_ty() const { return ret ? *ret : Ty::Void(); }

// A függvény és a benne létrehozott lambdák.
std::pair<TFunction, vector<TFunction>> FnChecker::function(const Function& f, const FnInfo& info) {
    vector<LocalId> params;
    for (size_t i = 0; i < f.params.size() && i < info.params.size(); i++)
        params.push_back(declare(f.params[i].name, info.params[i], f.params[i].pos));
    Ty rt = ret_ty();
    bool fallible_void = rt.k == TyK::Fallible && rt.a[0].k == TyK::Void;
    if (rt.k != TyK::Void && !fallible_void && !always_returns(f.body))
        throw CompileError(f.pos, "a(z) '" + f.name + "' függvény nem minden ágon ad vissza értéket");
    if (info.bpf) kep.felvesz(Kepesseg(KK::BpfKorny), f.pos);
    vector<TStmt> body = block(f.body);
    // a `-> !` függvény végére érve: sikeres visszatérés
    if (fallible_void) body.push_back(ok_return(ret_ty()));
    // a get() / wait() felfüggesztési pont: figyelmeztetés, ha modulállapotot használ a sima függvény
    if (get_hely) {
        bool allapot = false;
        for (auto& e : kep.elemek) if (e.first.k == KK::ModulAllapot) allapot = true;
        if (allapot && !info.is_async && !info.is_entry_main) {
            const SourceModule& m = (*program->modules)[module];
            CompileError w(*get_hely, "a(z) '" + f.name + "' modulváltozót használ, és a get() / wait() felfüggesztési pont: a függvény a várakozás alatt nem atomi (más feladat módosíthatja a modulállapotot)");
            fprintf(stderr, "%s\n", w.render_as("figyelmeztetés", m.file.string(), m.src).c_str());
        }
    }
    program->kepessegek[info.symbol] = std::move(kep);
    TFunction func;
    func.symbol = info.symbol;
    func.is_main = info.is_entry_main;
    func.params = std::move(params);
    func.ret = ret_ty();
    func.locals = std::move(locals);
    func.body = std::move(body);
    func.is_async = info.is_async;
    func.bpf = info.bpf;
    return {std::move(func), std::move(lambdas)};
}

// ---- nevek ----
optional<LocalId> FnChecker::lookup_local(const string& name) const {
    for (auto it = scopes.rbegin(); it != scopes.rend(); ++it) {
        auto f = it->find(name);
        if (f != it->end()) return f->second;
    }
    return std::nullopt;
}

// Változó-e a név (helyi, vagy lambdában a tartalmazó függvényből elkapható).
bool FnChecker::is_variable(const string& name) const { return lookup_local(name).has_value() || outer.count(name) > 0; }

// Változó feloldása; lambdában a külső változót elkapja (érték szerinti másolat).
optional<LocalId> FnChecker::resolve_var(const string& name) {
    if (auto id = lookup_local(name)) return id;
    auto it = outer.find(name);
    if (it == outer.end()) return std::nullopt;
    LocalId id = locals.size();
    locals.push_back(Local{name, it->second});
    scopes[0][name] = id;
    captures.emplace_back(name, id);
    captured.insert(id);
    return id;
}

const Symbol* FnChecker::module_symbol(const string& name) { return program->lookup_unqualified(module, *imports, name); }

// Ha `e` egy (helyi változóval nem takart) modulnév, visszaadja a nevét.
optional<string> FnChecker::module_alias(const Expr& e) const {
    if (e.kind == EK::Name && !is_variable(e.s) && imports->aliases.count(e.s)) return e.s;
    return std::nullopt;
}

const Symbol* FnChecker::qualified(const string& m, const string& name, Pos pos) { return program->lookup_qualified(*imports, m, name, pos); }

LocalId FnChecker::declare(const string& name, Ty ty, Pos pos) {
    if (is_variable(name)) throw CompileError(pos, "a(z) '" + name + "' már deklarálva van (felülíráshoz: " + name + " = ...)");
    if (module_symbol(name) || imports->aliases.count(name))
        throw CompileError(pos, "a(z) '" + name + "' már létezik modulszinten (nincs árnyékolás, válassz más nevet)");
    if (is_reserved(name)) throw CompileError(pos, "a(z) '" + name + "' foglalt név, nem lehet változónév");
    LocalId id = locals.size();
    locals.push_back(Local{name, std::move(ty)});
    scopes.back()[name] = id;
    return id;
}

vector<TStmt> FnChecker::block(const vector<Stmt>& stmts) {
    scopes.emplace_back();
    vector<TStmt> ki;
    ki.reserve(stmts.size() * 2);
    try {
        for (auto& s : stmts) {
            TStmt sor; sor.kind = TSK::Sor; sor.line = s.pos.line;
            ki.push_back(std::move(sor));
            ki.push_back(statement(s));
        }
    } catch (...) { scopes.pop_back(); throw; }
    scopes.pop_back();
    return ki;
}

// ---- utasítások ----
TStmt FnChecker::statement(const Stmt& stmt) {
    switch (stmt.kind) {
        case SK::Let: {
            optional<Ty> ann;
            if (stmt.ty) ann = program->resolve_type_p(module, *imports, *stmt.ty, tp);
            top_level = true;
            TExpr v = value_expect(*stmt.value, ann ? &*ann : nullptr);
            if (ann) expect(v, *ann, stmt.value->pos);
            // a kezdőérték kiértékelése a deklaráció előtt történik: `x := x + 1` hiba
            LocalId id = declare(stmt.name, v.ty, stmt.pos);
            Ty ty = v.ty;
            return store_local(id, ty, std::move(v));
        }
        case SK::Assign: {
            const Expr& target = *stmt.target;
            const Expr& value = *stmt.value;
            if (target.kind == EK::Index) {
                const Expr& base = *target.x;
                const Expr& index = *target.y;
                // BPF-map írása: m[k] = v
                if (auto bm = bpf_map(base)) {
                    auto& [idx, k, v] = *bm;
                    TExpr key = value_expect(index, &k);
                    expect(key, k, index.pos);
                    top_level = true;
                    TExpr val = value_expect(value, &v);
                    expect(val, v, value.pos);
                    TExpr e = rt_call("bpf_map_ir", {int_expr((int64_t)idx), std::move(key), std::move(val), int_expr((int64_t)stmt.pos.line)}, Ty::Void());
                    feljegyez(e, target.pos);
                    TStmt s; s.kind = TSK::Expr; s.e = Box<TExpr>(std::move(e));
                    return s;
                }
                optional<std::pair<TPlace, Ty>> bp;
                try { bp = place(base); } catch (CompileError&) {}
                if (bp && bp->second.k == TyK::Bajtok) {
                    TExpr i = value_expect(index, &(const Ty&)Ty::Int());
                    expect(i, Ty::Int(), index.pos);
                    top_level = true;
                    Ty u8 = u8_ty();
                    TExpr v = value_expect(value, &u8);
                    expect(v, u8, value.pos);
                    TExpr e(XK::ListMut, Ty::Void());
                    e.listmut = ListMut::BajtIr; e.place = Box<TPlace>(std::move(bp->first)); e.args.push_back(std::move(i)); e.args.push_back(std::move(v));
                    e.line = stmt.pos.line;
                    TStmt s; s.kind = TSK::Expr; s.e = Box<TExpr>(std::move(e));
                    return s;
                }
            }
            auto [pl, ty] = place(target);
            if (pl.root.global) kep.felvesz(Kepesseg(KK::ModulAllapot), target.pos);
            for (auto& a : pl.path) if (a.k == AccK::Field) { kep.felvesz(Kepesseg(KK::MezoIras), target.pos); break; }
            top_level = true;
            TExpr v = value_expect(value, &ty);
            expect(v, ty, value.pos);
            return store_stmt(Box<TPlace>(std::move(pl)), std::move(v));
        }
        case SK::Expr: {
            const Expr& e = *stmt.value;
            if (e.kind == EK::Else) {
                // utasításként az érték eldobódik: a kezelőnek nem kell tartalékértéket adnia
                TStmt s; s.kind = TSK::Expr;
                s.e = Box<TExpr>(else_expr(*e.x, e.err, e.handler, e.pos, true));
                return s;
            }
            top_level = true;
            TExpr v = expr(e, nullptr);
            if (v.ty.k == TyK::Fallible)
                throw CompileError(e.pos, "a hiba kezeletlen: használd a try-t (továbbadás) vagy az else-t (helyben kezelés)");
            TStmt s; s.kind = TSK::Expr; s.e = Box<TExpr>(std::move(v));
            return s;
        }
        case SK::Atiranyit: {
            // a célok előbb értékelődnek ki (a bash is előbb nyitja meg a fájlokat)
            kep.felvesz(Kepesseg(KK::Atiranyitas), stmt.celok[0].pos);
            vector<TCel> tcelok;
            for (auto& c : stmt.celok) {
                top_level = true;
                TExpr v = value_expect(*c.cel, &(const Ty&)Ty::Str());
                if (v.ty != Ty::Str())
                    throw CompileError(c.cel->pos, "az átirányítás célja fájlnév (string) kell legyen, nem " + v.ty.name());
                TCel tc; tc.fd = c.fd; tc.hozzafuz = c.hozzafuz; tc.cel = Box<TExpr>(std::move(v));
                tcelok.push_back(std::move(tc));
            }
            Stmt belso_src; belso_src.kind = SK::Expr; belso_src.pos = stmt.pos; belso_src.value = Box<Expr>(*stmt.value);
            TStmt belso = statement(belso_src);
            TStmt s; s.kind = TSK::Atiranyit; s.celok = std::move(tcelok); s.inner = Box<TStmt>(std::move(belso)); s.line = stmt.pos.line;
            return s;
        }
        case SK::Return: {
            if (!ret) {
                // lambda kikövetkeztetett visszatérési típussal: az első return dönt
                TStmt s; s.kind = TSK::Return;
                if (stmt.value) {
                    top_level = true;
                    TExpr v = value_expect(*stmt.value, nullptr);
                    ret = v.ty;
                    s.has_e = true; s.e = Box<TExpr>(std::move(v));
                } else ret = Ty::Void();
                return s;
            }
            Ty rt = ret_ty();
            TStmt s; s.kind = TSK::Return;
            if (!stmt.value) {
                if (rt.k == TyK::Void) return s;
                if (rt.k == TyK::Fallible && rt.a[0].k == TyK::Void) return ok_return(rt);
                throw CompileError(stmt.pos, "a 'return' után érték kell (" + rt.name() + ")");
            }
            if (rt.k == TyK::Void) throw CompileError(stmt.value->pos, "ez a függvény nem ad vissza értéket (nincs '-> típus')");
            top_level = true;
            TExpr v = value_expect(*stmt.value, &rt);
            expect(v, rt, stmt.value->pos);
            s.has_e = true; s.e = Box<TExpr>(std::move(v));
            return s;
        }
        case SK::While: {
            kep.felvesz(Kepesseg(KK::NemKorlatosCiklus, "while"), stmt.pos);
            TExpr c = condition(*stmt.target);
            loop_depth++;
            vector<TStmt> b;
            try { b = block(stmt.body); } catch (...) { loop_depth--; throw; }
            loop_depth--;
            TStmt s; s.kind = TSK::While; s.e = Box<TExpr>(std::move(c)); s.body = std::move(b);
            return s;
        }
        case SK::For: {
            // több utasításra bomlik: egy feltétel nélküli if-blokkba csomagolva adjuk vissza
            vector<TStmt> stmts = for_loop(stmt.vars, *stmt.target, stmt.range_end ? &*stmt.range_end : nullptr, stmt.body, stmt.pos);
            TStmt s; s.kind = TSK::If; s.else_body = std::move(stmts);
            return s;
        }
        case SK::Break: case SK::Continue: {
            if (loop_depth == 0) throw CompileError(stmt.pos, "break / continue csak cikluson belül állhat");
            TStmt s; s.kind = stmt.kind == SK::Break ? TSK::Break : TSK::Continue;
            return s;
        }
        case SK::Match: return match_stmt(*stmt.value, stmt.arms, stmt.pos);
        case SK::LetTuple: {
            top_level = true;
            TExpr v = value_expect(*stmt.value, nullptr);
            if (v.ty.k != TyK::Tuple)
                throw CompileError(stmt.value->pos, "ennest vár (pl. egy -> (int, string) függvény eredményét), de ez '" + v.ty.name() + "'");
            vector<Ty> tagok = v.ty.a;
            if (tagok.size() != stmt.vars.size())
                throw CompileError(stmt.pos, "az ennes " + std::to_string(tagok.size()) + " tagú, de " + std::to_string(stmt.vars.size()) + " név áll a bal oldalon");
            Ty ty = v.ty;
            LocalId tmp = hidden_local("__ennes", ty);
            vector<TStmt> st;
            st.push_back(store_local(tmp, ty, std::move(v)));
            for (size_t i = 0; i < stmt.vars.size(); i++) {
                auto& [n, p] = stmt.vars[i];
                if (n == "_") continue;
                LocalId id = declare(n, tagok[i], p);
                TExpr ertek(XK::Field, tagok[i]);
                ertek.x = Box<TExpr>(lokal(tmp, ty)); ertek.id = i;
                st.push_back(store_local(id, tagok[i], std::move(ertek)));
            }
            TStmt s; s.kind = TSK::If;
            s.branches.emplace_back(bool_lit(true), std::move(st));
            return s;
        }
        case SK::If: {
            TStmt s; s.kind = TSK::If;
            for (auto& br : stmt.branches) {
                TExpr c = condition(br.cond);
                vector<TStmt> b = block(br.body);
                s.branches.emplace_back(std::move(c), std::move(b));
            }
            if (stmt.else_body) s.else_body = block(*stmt.else_body);
            return s;
        }
    }
    throw CompileError(stmt.pos, "ismeretlen utasítás");
}

// Írható hely feloldása: változó, mező vagy listaelem (tetszőleges láncban).
std::pair<TPlace, Ty> FnChecker::place(const Expr& e) {
    switch (e.kind) {
        case EK::Name: {
            const string& name = e.s;
            if (auto id = resolve_var(name)) {
                if (captured.count(*id))
                    throw CompileError(e.pos, "a(z) '" + name + "' a lambdán kívüli változó: érték szerint van elkapva, nem írható");
                Ty ty = locals[*id].ty;
                TPlace p; p.root = Root{false, *id}; p.root_ty = ty;
                return {std::move(p), ty};
            }
            auto& syms = program->infos[module].symbols;
            auto own = syms.find(name);
            const Symbol* ms = module_symbol(name);
            string msg;
            if (own != syms.end() && own->second.k == SymK::Global && program->bpf_map_of.count(own->second.id)) msg = bpf_map_hiba(name);
            else if (own != syms.end() && own->second.k == SymK::Global) {
                TPlace p; p.root = Root{true, own->second.id}; p.root_ty = own->second.ty;
                return {std::move(p), own->second.ty};
            }
            else if (ms && ms->k == SymK::Const) msg = "a(z) '" + name + "' konstans, nem írható felül";
            else if (ms && ms->k == SymK::Function) msg = "a(z) '" + name + "' függvény, nem írható felül";
            else if (ms && ms->k == SymK::Record) msg = "a(z) '" + name + "' rekordtípus, nem írható felül";
            else msg = "a(z) '" + name + "' nincs deklarálva (új változó: " + name + " := ...)";
            throw CompileError(e.pos, msg);
        }
        case EK::Field: {
            if (auto m = module_alias(*e.x)) throw CompileError(e.pos, "a(z) '" + *m + "." + e.s + "' más modul eleme, nem írható felül");
            auto [pl, ty] = place(*e.x);
            auto [idx, fty] = field_of(ty, e.s, e.pos);
            Access a; a.k = AccK::Field; a.idx = idx;
            pl.path.push_back(std::move(a));
            return {std::move(pl), std::move(fty)};
        }
        case EK::Index: {
            auto [pl, ty] = place(*e.x);
            if (ty.k == TyK::Str) throw CompileError(e.pos, "a string nem módosítható; új szöveg: s.szelet(...) + ...");
            if (ty.k == TyK::Bajtok) throw CompileError(e.pos, "a bájtsor eleme csak közvetlenül írható: b[i] = x");
            if (ty.k == TyK::Map) {
                Ty k = ty.a[0], v = ty.a[1];
                TExpr key = value_expect(*e.y, &k);
                expect(key, k, e.y->pos);
                Access a; a.k = AccK::MapKey; a.idx = e.pos.line; a.e = Box<TExpr>(std::move(key));
                pl.path.push_back(std::move(a));
                return {std::move(pl), std::move(v)};
            }
            if (ty.k != TyK::List) throw CompileError(e.pos, "'" + ty.name() + "' nem indexelhető");
            TExpr i = value_expect(*e.y, &(const Ty&)Ty::Int());
            expect(i, Ty::Int(), e.y->pos);
            Access a; a.k = AccK::Index; a.idx = e.pos.line; a.e = Box<TExpr>(std::move(i));
            pl.path.push_back(std::move(a));
            return {std::move(pl), ty.a[0]};
        }
        default:
            throw CompileError(e.pos, "értékadás bal oldalán változó, mező (p.x) vagy listaelem (xs[i]) állhat");
    }
}

std::pair<size_t, Ty> FnChecker::field_of(const Ty& ty, const string& field, Pos pos) {
    if (ty.k != TyK::Record) {
        string hint = (ty.k == TyK::List || ty.k == TyK::Str) ? " (hossz: len(x))" : "";
        throw CompileError(pos, "a(z) '" + ty.name() + "' típusnak nincsenek mezői" + hint);
    }
    const TRecord& rec = program->records[ty.id];
    for (size_t i = 0; i < rec.fields.size(); i++)
        if (rec.fields[i].first == field) return {i, rec.fields[i].second};
    throw CompileError(pos, "a(z) '" + ty.name_ + "' rekordnak nincs '" + field + "' mezője");
}

TExpr FnChecker::condition(const Expr& e) {
    TExpr v = value_expect(e, nullptr);
    if (v.ty != Ty::Bool())
        throw CompileError(e.pos, "a feltételnek 'bool' típusúnak kell lennie, de '" + v.ty.name() + "' (pl. x != 0)");
    return v;
}

// ---- kifejezések ----

// Értéket adó kifejezés (nem lehet `semmi` típusú). Az `expected` típus segít kikövetkeztetni.
TExpr FnChecker::value_expect(const Expr& e, const Ty* expected) {
    TExpr v = expr(e, expected);
    if (v.ty.k == TyK::Void) throw CompileError(e.pos, "a kifejezésnek nincs értéke");
    // T érték ott, ahol T! kell: sikeres értékként becsomagoljuk
    if (expected && expected->k == TyK::Fallible && v.ty == expected->a[0]) {
        Ty ty = *expected;
        TExpr m(XK::MakeOk, ty);
        m.x = Box<TExpr>(std::move(v));
        return m;
    }
    return v;
}

TExpr FnChecker::expr(const Expr& e, const Ty* expected) {
    TExpr v = expr_belso(e, expected);
    feljegyez(v, e.pos);
    return v;
}
