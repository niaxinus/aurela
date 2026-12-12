// Típusellenőrző, 2. rész: a Checker metódusai (modulfeldolgozás, importok, típusfeloldás, példányosítás).
#include <algorithm>
#include "typeck_int.hpp"

using V = vector<Ty>;

static string join(const vector<string>& v, const string& sep) {
    string s;
    for (size_t i = 0; i < v.size(); i++) s += (i ? sep : "") + v[i];
    return s;
}
static string join_ty(const vector<Ty>& v) {
    string s;
    for (size_t i = 0; i < v.size(); i++) s += (i ? ", " : "") + v[i].name();
    return s;
}
static const uint32_t BPF_MAP_MERET = 10240;

void Checker::module(size_t mi) {
    const SourceModule& src = (*modules)[mi];
    const Module& ast = src.ast;
    bool is_entry = src.name == ENTRY_MODULE && mi == modules->size() - 1;
    infos.push_back(ModuleInfo{src.name, {}});

    auto imports_p = std::make_shared<Imports>(this->imports(ast));
    importok.push_back(imports_p);
    const Imports& imports = *imports_p;

    // 1. rekordnevek (a mezők hivatkozhatnak később definiált rekordra is)
    vector<std::pair<RecordId, const Record*>> record_ids;
    for (auto& item : ast.items) {
        if (item.kind != IK::Record) continue;
        const Record& r = item.record;
        check_new_name(mi, imports, r.name, r.pos);
        if (!r.tipus_parameterek.empty()) {
            if (r.packed) throw CompileError(r.pos, "packed record nem lehet generikus");
            size_t idx = gen_records.size();
            gen_records.push_back(GenRec{mi, &r});
            Symbol s; s.k = SymK::GenRecord; s.id = idx; s.is_public = r.is_public;
            infos[mi].symbols[r.name] = std::move(s);
            continue;
        }
        RecordId id = records.size();
        records.push_back(TRecord{src.name + "." + r.name, r.name, {}, false, r.packed});
        record_module.push_back(mi);
        Symbol s; s.k = SymK::Record; s.id = id; s.is_public = r.is_public;
        infos[mi].symbols[r.name] = std::move(s);
        record_ids.emplace_back(id, &r);
    }
    // 1/b. felsorolt típusok: a név és a változatok rekordjai (a mezők a 2. lépésben)
    vector<std::pair<size_t, const EnumDef*>> enum_ids;
    for (auto& item : ast.items) {
        if (item.kind != IK::Enum) continue;
        const EnumDef& en = item.enum_def;
        check_new_name(mi, imports, en.name, en.pos);
        size_t id = enums.size();
        vector<TEnumVariant> variants;
        std::set<string> nevek;
        for (auto& v : en.variants) {
            if (!nevek.insert(v.name).second) throw CompileError(v.pos, "ismétlődő változatnév: '" + v.name + "'");
            RecordId rid = records.size();
            records.push_back(TRecord{src.name + "." + en.name + "." + v.name, v.name, {}, true, false});
            record_module.push_back(mi);
            variants.push_back(TEnumVariant{v.name, rid, {}});
        }
        enums.push_back(TEnum{en.name, std::move(variants)});
        enum_module.push_back(mi);
        Symbol s; s.k = SymK::Enum; s.id = id; s.is_public = en.is_public;
        infos[mi].symbols[en.name] = std::move(s);
        enum_ids.emplace_back(id, &en);
    }
    // 2. rekordmezők
    for (auto& [id, en] : enum_ids) {
        for (size_t vi = 0; vi < en->variants.size(); vi++) {
            auto& v = en->variants[vi];
            std::set<string> seen;
            vector<std::pair<string, Ty>> fields{{"", Ty::Int()}};
            vector<std::pair<string, Ty>> adat;
            for (auto& f : v.fields) {
                if (!seen.insert(f.name).second) throw CompileError(f.pos, "ismétlődő mezőnév: '" + f.name + "'");
                Ty ty = resolve_type(mi, imports, f.ty);
                if (en->is_public && tartalmaz_mutatot(ty)) throw mutato_kifele(f.pos);
                fields.emplace_back(f.name, ty);
                adat.emplace_back(f.name, ty);
            }
            RecordId rid = enums[id].variants[vi].rec;
            records[rid].fields = std::move(fields);
            enums[id].variants[vi].fields = std::move(adat);
        }
    }
    for (auto& [id, r] : record_ids) {
        std::set<string> seen;
        vector<std::pair<string, Ty>> fields;
        for (auto& f : r->fields) {
            if (!seen.insert(f.name).second) throw CompileError(f.pos, "ismétlődő mezőnév: '" + f.name + "'");
            Ty ty = resolve_type(mi, imports, f.ty);
            if (r->is_public && tartalmaz_mutatot(ty)) throw mutato_kifele(f.pos);
            if (r->packed && ty.k != TyK::Fixed)
                throw CompileError(f.ty.pos, "a packed record mezője fix szélességű egész lehet (u8, u16, u32, u64, i8, i16, i32), nem '" + ty.name() + "'");
            fields.emplace_back(f.name, std::move(ty));
        }
        records[id].fields = std::move(fields);
        if (r->packed) functions.push_back(packed_olvaso(records[id], id));
    }

    // 3. függvényszignatúrák (a függvények sorrendje tetszőleges)
    for (auto& item : ast.items) {
        if (item.kind != IK::Function) continue;
        const Function& f = item.function;
        check_new_name(mi, imports, f.name, f.pos);
        if (!f.tipus_parameterek.empty()) {
            if (f.bpf) throw CompileError(f.pos, "BPF-program nem lehet generikus");
            if (is_entry && f.name == "main") throw CompileError(f.pos, "a 'main' nem lehet generikus");
            size_t idx = gen_fns.size();
            gen_fns.push_back(GenFn{mi, &f, src.name + "." + f.name});
            Symbol s; s.k = SymK::GenFn; s.id = idx; s.is_public = f.is_public;
            infos[mi].symbols[f.name] = std::move(s);
            continue;
        }
        vector<Ty> params;
        for (auto& p : f.params) params.push_back(resolve_type(mi, imports, p.ty));
        Ty ret = f.ret ? resolve_type(mi, imports, *f.ret) : Ty::Void();
        bool mut = tartalmaz_mutatot(ret);
        for (auto& p : params) if (tartalmaz_mutatot(p)) mut = true;
        if (f.is_public && mut) throw mutato_kifele(f.pos);
        bool is_entry_main = is_entry && f.name == "main";
        optional<string> bpf_tipus;
        if (f.bpf) {
            string symbol = src.name + "." + f.name;
            bpf_program(f.bpf->first, f.bpf->second, f, params, ret, symbol);
            bpf_tipus = f.bpf->first;
        }
        if (is_entry_main && (!params.empty() || ret != Ty::Void() || f.is_async))
            throw CompileError(f.pos, "a 'main' függvénynek nem lehet paramétere és visszatérési típusa, és nem lehet async (await benne is használható)");
        FnInfo info;
        info.symbol = src.name + "." + f.name;
        info.params = std::move(params);
        info.ret = std::move(ret);
        info.is_public = f.is_public;
        info.is_entry_main = is_entry_main;
        info.is_async = f.is_async;
        info.bpf = bpf_tipus;
        Symbol s; s.k = SymK::Function; s.fn = std::move(info);
        infos[mi].symbols[f.name] = std::move(s);
    }
    // 3/b. extern (C) függvények
    for (auto& item : ast.items) {
        if (item.kind != IK::Extern) continue;
        const Extern& x = item.ext;
        if (!ast.unsafe_)
            throw CompileError(x.pos, "extern függvény csak unsafe module-ban deklarálható (a fájl első sora: unsafe module <név>)");
        check_new_name(mi, imports, x.name, x.pos);
        vector<Ty> params;
        for (auto& p : x.params) {
            Ty t = resolve_type(mi, imports, p.ty);
            TyK k = t.k;
            if (!(k == TyK::Int || k == TyK::Fixed || k == TyK::Float || k == TyK::F32 || k == TyK::Bool || k == TyK::Mutato || k == TyK::Str || k == TyK::Bajtok))
                throw CompileError(p.ty.pos, "extern paraméter szám, bool, mutato, string vagy bajtok lehet, nem '" + t.name() + "'");
            params.push_back(std::move(t));
        }
        Ty ret = Ty::Void();
        if (x.ret) {
            Ty r = resolve_type(mi, imports, *x.ret);
            TyK k = r.k;
            if (!(k == TyK::Int || k == TyK::Fixed || k == TyK::Float || k == TyK::F32 || k == TyK::Bool || k == TyK::Mutato))
                throw CompileError(x.ret->pos, "extern eredménye szám, bool vagy mutato lehet, nem '" + r.name() + "' (C-szöveghez: mutato és memoria.szoveg)");
            ret = std::move(r);
        }
        if (x.konyvtar != "C") konyvtarak.insert(x.konyvtar);
        FnInfo info;
        info.symbol = x.name;
        info.params = std::move(params);
        info.ret = std::move(ret);
        info.kulso = x.konyvtar;
        Symbol s; s.k = SymK::Function; s.fn = std::move(info);
        infos[mi].symbols[x.name] = std::move(s);
    }
    if (is_entry && kell_main) {
        auto it = infos[mi].symbols.find("main");
        if (it == infos[mi].symbols.end() || it->second.k != SymK::Function)
            throw CompileError(Pos(1, 1), "hiányzik a 'main' függvény");
    }

    // 4. konstansok és modulváltozók, a forrás sorrendjében
    bool bpf_modul = false;
    for (auto& i : ast.items) if (i.kind == IK::Function && i.function.bpf) bpf_modul = true;
    for (auto& item : ast.items) {
        if (item.kind != IK::Const && item.kind != IK::Global) continue;
        const Binding& b = item.binding;
        bool is_const = item.kind == IK::Const;
        check_new_name(mi, imports, b.name, b.pos);
        // gyűrűpuffer: `esemenyek: bpf.Gyuru[Riasztas] = bpf.gyuru(65536)`
        if (!is_const && b.ty) {
            optional<Ty> gy;
            try { Ty t = resolve_type(mi, imports, *b.ty); if (t.k == TyK::BpfGyuru) gy = std::move(t); } catch (CompileError&) {}
            if (gy) { this->gyuru(mi, b, gy->id, gy->name_, bpf_modul); continue; }
        }
        ConstVal value = const_value(mi, imports, b, is_const);
        Symbol sym;
        if (is_const) {
            sym.k = SymK::Const; sym.value = std::move(value); sym.is_public = b.is_public;
        } else {
            size_t id = globals.size();
            Ty ty = value.ty();
            // a BPF-programot tartalmazó modul szótárai BPF-mapek
            if (bpf_modul && ty.k == TyK::Map) {
                auto jo = [](const Ty& t) { return t.k == TyK::Int || t.k == TyK::Fixed || t.k == TyK::Bool; };
                if (!jo(ty.a[0]) || !jo(ty.a[1]))
                    throw CompileError(b.pos, "BPF-modulban a szótár BPF-map lesz: kulcsa és értéke egész szám vagy bool lehet, nem '" + ty.name() + "'");
                bpf_map_of[id] = bpf_mapok.size();
                bpf_mapok.push_back(BpfMap{id, src.name + "." + b.name, ty.a[0], ty.a[1], BPF_MAP_MERET, std::nullopt});
            }
            globals.push_back(TGlobal{src.name + "." + b.name, ty, std::move(value)});
            sym.k = SymK::Global; sym.id = id; sym.ty = ty;
        }
        infos[mi].symbols[b.name] = std::move(sym);
    }

    // 5. függvénytörzsek
    vector<TFunction> fns;
    for (auto& item : ast.items) {
        if (item.kind != IK::Function) continue;
        const Function& f = item.function;
        if (!f.tipus_parameterek.empty()) continue;  // a generikus függvény a hívásainál példányosul
        FnInfo info = infos[mi].symbols.at(f.name).fn;
        FnChecker checker(this, mi, &imports, info.symbol, info.ret, false);
        checker.can_await = info.is_async || info.is_entry_main;
        checker.is_main = info.is_entry_main;
        auto [func, lambdas] = checker.function(f, info);
        fns.push_back(std::move(func));
        for (auto& l : lambdas) fns.push_back(std::move(l));
    }
    for (auto& f : fns) functions.push_back(std::move(f));

    // 6. az init blokk: a main-hez hasonlóan await és try is állhat benne
    optional<Pos> volt;
    for (auto& item : ast.items) {
        if (item.kind != IK::Init) continue;
        const Test& t = item.test;
        if (volt) throw CompileError(t.pos, "egy modulban csak egy init blokk lehet (az első: " + std::to_string(volt->line) + ". sor)");
        volt = t.pos;
        Function f;
        f.name = "__init";
        f.body = t.body;
        f.pos = t.pos;
        FnInfo info;
        info.symbol = src.name + ".__init";
        info.ret = Ty::Void();
        FnChecker checker(this, mi, &imports, info.symbol, Ty::Void(), false);
        checker.can_await = true;
        checker.is_main = true;
        auto [func, lambdas] = checker.function(f, info);
        functions.push_back(std::move(func));
        for (auto& l : lambdas) functions.push_back(std::move(l));
        initek.push_back(info.symbol);
    }
}

// Gyűrűpuffer modulváltozó: BPF-map (RINGBUF) és a natív olvasója (`<név>.fogad(ms) -> T!`).
void Checker::gyuru(size_t mi, const Binding& b, RecordId rid, string rnev, bool bpf_modul) {
    if (!bpf_modul) throw CompileError(b.pos, "gyűrűpuffer csak BPF-programot (@bpf) tartalmazó modulban lehet");
    int64_t meret = -1;
    const Expr& v = b.value;
    if (v.kind == EK::Call && v.args.size() == 1) {
        const Expr& c = *v.x;
        if (c.kind == EK::Field && c.s == "gyuru" && (*c.x).kind == EK::Name && (*c.x).s == "bpf") {
            if ((*v.args[0].value).kind == EK::Int) meret = (*v.args[0].value).i;
        }
    }
    if (meret < 4096 || meret > (1 << 30) || (meret & (meret - 1)) != 0)
        throw CompileError(b.value.pos, "a gyűrűpuffer kezdőértéke bpf.gyuru(méret), ahol a méret 4096 és 2^30 közötti kettőhatvány (bájt)");
    string modnev = infos[mi].name;
    size_t id = globals.size();
    Ty ty = Ty::BpfGyuru(rid, rnev);
    globals.push_back(TGlobal{modnev + "." + b.name, ty, ConstVal::Int(0)});
    size_t idx = bpf_mapok.size();
    bpf_map_of[id] = idx;
    string nev = modnev + "." + b.name;
    bpf_mapok.push_back(BpfMap{id, nev, Ty::Void(), Ty::Void(), (uint32_t)meret, rid});
    // a natív olvasó: b := try bpf_gyuru_fogad(map, ms); return Rekord.olvas(b, 0)
    Ty rec_ty = Ty::Record(rid, records[rid].name);
    Ty ret = Ty::hibas(rec_ty);
    TExpr fogad(XK::RtCall, Ty::hibas(Ty::Bajtok()));
    fogad.s = "bpf_gyuru_fogad";
    fogad.args.push_back(int_expr((int64_t)idx));
    { TExpr l(XK::Local, Ty::Int()); l.id = 0; fogad.args.push_back(std::move(l)); }
    TExpr probalt(XK::Try, Ty::Bajtok());
    probalt.x = Box<TExpr>(std::move(fogad)); probalt.b = false; probalt.line = b.pos.line;
    TExpr olvas(XK::Call, ret);
    olvas.s = records[rid].symbol + ".olvas";
    { TExpr l(XK::Local, Ty::Bajtok()); l.id = 1; olvas.args.push_back(std::move(l)); }
    olvas.args.push_back(int_expr(0));
    auto hely = [](LocalId id_, Ty t) { TPlace p; p.root = Root{false, id_}; p.root_ty = std::move(t); return Box<TPlace>(std::move(p)); };
    TFunction f;
    f.symbol = nev + ".fogad";
    f.params = {0};
    f.locals = {Local{"ms", Ty::Int()}, Local{"#adat", Ty::Bajtok()}};
    f.ret = ret;
    TStmt st; st.kind = TSK::Store; st.place = hely(1, Ty::Bajtok()); st.e = Box<TExpr>(std::move(probalt));
    TStmt rt; rt.kind = TSK::Return; rt.has_e = true; rt.e = Box<TExpr>(std::move(olvas));
    f.body.push_back(std::move(st));
    f.body.push_back(std::move(rt));
    functions.push_back(std::move(f));
    Symbol s; s.k = SymK::Global; s.id = id; s.ty = ty;
    infos[mi].symbols[b.name] = std::move(s);
}

// Egy `@bpf("…")` jelölésű függvény szignatúrájának ellenőrzése és nyilvántartásba vétele.
void Checker::bpf_program(const string& tipus, Pos jpos, const Function& f, const vector<Ty>& params, const Ty& ret, const string& symbol) {
    BpfKorny korny;
    auto lsm_ok = [&]() {
        if (tipus.rfind("lsm/", 0) != 0) return false;
        string h = tipus.substr(4);
        if (h.empty()) return false;
        for (unsigned char c : h) if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_')) return false;
        return true;
    };
    size_t slashes = std::count(tipus.begin(), tipus.end(), '/');
    if (tipus == "xdp") korny = BpfKorny::Xdp;
    else if (tipus.rfind("tracepoint/", 0) == 0 && slashes == 2 && tipus.back() != '/') korny = BpfKorny::Tracepoint;
    else if (lsm_ok()) korny = BpfKorny::Lsm;
    else if (tipus.rfind("sched_ext/", 0) == 0) {
        string v = tipus.substr(10);
        if (std::find(SCX_VISSZAHIVASOK.begin(), SCX_VISSZAHIVASOK.end(), v) == SCX_VISSZAHIVASOK.end())
            throw CompileError(jpos, "ismeretlen sched_ext-visszahívás: '" + v + "' (létezik: " + join(SCX_VISSZAHIVASOK, ", ") + ")");
        korny = BpfKorny::Utemezo;
    } else {
        throw CompileError(jpos, "ismeretlen BPF-programtípus: '" + tipus + "' (létezik: \"xdp\", \"tracepoint/<kategória>/<név>\", \"lsm/<horog>\", \"sched_ext/<visszahívás>\")");
    }
    if (f.is_async) throw CompileError(f.pos, "BPF-program nem lehet async");
    if (!(params.size() == 1 && params[0] == Ty::BpfKornyezet(korny)))
        throw CompileError(f.pos, "a @bpf(\"" + tipus + "\") függvény egyetlen paramétere " + bpf_korny_nev(korny) + " típusú (pl. fn " + f.name + "(k: " + bpf_korny_nev(korny) + ") -> int)");
    if (ret != Ty::Int())
        throw CompileError(f.pos, "a BPF-program visszatérési típusa int (XDP-nél a döntés: bpf.ATENGED, bpf.ELDOB …)");
    bpf_programok.push_back(BpfProgram{symbol, tipus});
}

// A `use` sorok feldolgozása.
Imports Checker::imports(const Module& ast) {
    Imports imports;
    for (auto& u : ast.uses) {
        string dotted = join(u.path, ".");
        if (dotted == "memoria" && !ast.unsafe_)
            throw CompileError(u.pos, "a memoria modul (nyers memória) csak unsafe module-ban használható");
        Target target;
        auto ix = index.find(dotted);
        if (ix != index.end()) target = Target::Module(ix->second);
        else {
            bool van = false;
            for (auto& b : BUILTIN_MODULES) if (b == dotted) van = true;
            if (!van) { fprintf(stderr, "a betöltő minden modult betöltött\n"); abort(); }
            target = Target::Builtin(dotted);
        }
        string local = u.local_name();
        if (is_reserved(local)) throw CompileError(u.pos, "a(z) '" + local + "' foglalt név, nem lehet modulnév");
        if (imports.aliases.count(local)) {
            imports.aliases[local] = target;
            throw CompileError(u.pos, "a(z) '" + local + "' modulnév már foglalt ebben a fájlban (használj 'as'-t)");
        }
        imports.aliases[local] = target;
        for (auto& [name, pos] : u.names) {
            bool exists;
            if (target.builtin) exists = builtin_exists(target.name, name);
            else {
                auto& syms = infos[target.module].symbols;
                auto it = syms.find(name);
                if (it != syms.end() && it->second.pub()) exists = true;
                else if (it != syms.end()) throw private_error(name, dotted, pos);
                else exists = false;
            }
            if (!exists) throw CompileError(pos, "a(z) '" + dotted + "' modulban nincs '" + name + "' nevű elem");
            bool volt = imports.names.count(name) > 0;
            imports.names[name] = target;
            if (imports.aliases.count(name) || volt) throw CompileError(pos, "a(z) '" + name + "' név már importálva van");
        }
    }
    return imports;
}

// Új modulszintű név: nem ütközhet foglalt névvel, más elemmel vagy importtal.
void Checker::check_new_name(size_t mi, const Imports& imports, const string& name, Pos pos) {
    if (is_reserved(name)) throw CompileError(pos, "a(z) '" + name + "' foglalt név (típus vagy beépített függvény)");
    if (infos[mi].symbols.count(name)) throw CompileError(pos, "a(z) '" + name + "' már definiálva van ebben a modulban");
    if (imports.aliases.count(name) || imports.names.count(name)) throw CompileError(pos, "a(z) '" + name + "' ütközik egy importált névvel");
}

Ty Checker::resolve_type(size_t mi, const Imports& imports, const TypeExpr& t) {
    return resolve_type_p(mi, imports, t, TyMap{});
}

// Típusfeloldás a típusparaméterek behelyettesítésével (`tp`: név → típus).
Ty Checker::resolve_type_p(size_t mi, const Imports& imports, const TypeExpr& t, const TyMap& tp) {
    auto rt = [&](const TypeExpr& x) { return resolve_type_p(mi, imports, x, tp); };
    auto bpf_alias = [&](const string& m) {
        auto it = imports.aliases.find(m);
        return it != imports.aliases.end() && it->second == Target::Builtin("bpf");
    };
    const vector<string>* path = nullptr;
    switch (t.kind) {
        case TEK::List: return Ty::List(rt(*t.a));
        case TEK::Fn: {
            vector<Ty> params;
            for (auto& p : t.args) params.push_back(rt(p));
            Ty ret = t.b ? rt(*t.b) : Ty::Void();
            return Ty::Fn(std::move(params), std::move(ret));
        }
        case TEK::Map: {
            Ty key = rt(*t.a);
            if (!(key.k == TyK::Int || key.k == TyK::Str || key.k == TyK::Bool || key.k == TyK::Fixed || key.k == TyK::Atom))
                throw CompileError(t.a->pos, "a szótár kulcsa egész szám, string, bool vagy atom lehet, nem '" + key.name() + "'");
            Ty value = rt(*t.b);
            return Ty::Map(std::move(key), std::move(value));
        }
        case TEK::Tuple: {
            vector<Ty> tys;
            for (auto& x : t.args) tys.push_back(rt(x));
            return Ty::Tuple(std::move(tys));
        }
        case TEK::Fallible: {
            Ty inner = t.a ? rt(*t.a) : Ty::Void();
            if (inner.k == TyK::Fallible) throw CompileError(t.pos, "a T!! nem értelmes típus");
            Ty hiba = Ty::Str();
            if (t.b) {
                Ty e = rt(*t.b);
                if (!(e.k == TyK::Enum || e.k == TyK::Record || e.k == TyK::Str))
                    throw CompileError(t.b->pos, "a hiba típusa felsorolt típus, rekord vagy szöveg legyen, nem '" + e.name() + "'");
                hiba = std::move(e);
            }
            return Ty::Fallible(std::move(inner), std::move(hiba));
        }
        case TEK::Applied: {
            auto& p = t.path;
            auto& args = t.args;
            if (p.size() == 1 && p[0] == "Task" && args.size() == 1) return Ty::Task(rt(args[0]));
            if (p.size() == 1 && p[0] == "Csatorna" && args.size() == 1) return Ty::Csatorna(rt(args[0]));
            if (p.size() == 2 && args.size() == 1 && p[1] == "Gyuru" && bpf_alias(p[0])) {
                Ty elem = rt(args[0]);
                if (elem.k == TyK::Record && records[elem.id].packed) return Ty::BpfGyuru(elem.id, elem.name_);
                throw CompileError(args[0].pos, "a gyűrűpuffer eleme packed record legyen, nem '" + elem.name() + "'");
            }
            const Symbol* sym = nullptr;
            if (p.size() == 1) sym = lookup_unqualified(mi, imports, p[0]);
            else if (p.size() == 2) sym = lookup_qualified(imports, p[0], p[1], t.pos);
            if (sym && sym->k == SymK::GenRecord) {
                vector<Ty> tys;
                for (auto& a : args) tys.push_back(rt(a));
                RecordId id = rekord_peldany(sym->id, std::move(tys), t.pos);
                return Ty::Record(id, records[id].name);
            }
            throw CompileError(t.pos, "ismeretlen paraméterezett típus: '" + join(p, ".") + "[...]' (létezik: Task[T], Csatorna[T])");
        }
        case TEK::Named: path = &t.path; break;
    }
    const vector<string>& pth = *path;
    const Symbol* sym = nullptr;
    if (pth.size() == 1) {
        const string& name = pth[0];
        auto itp = tp.find(name);
        if (itp != tp.end()) return itp->second;
        if (auto ty = Ty::from_name(name)) return *ty;
        if (name == "Task") return Ty::Task(Ty::Void());
        sym = lookup_unqualified(mi, imports, name);
        bool rek = sym && sym->k == SymK::Record;
        if (name == "mutato" && !rek) {
            if (!(*modules)[mi].ast.unsafe_) throw CompileError(t.pos, "a 'mutato' (nyers C-mutató) csak unsafe module-ban használható");
            return Ty::Mutato();
        }
        if (name == "bajtok" && !rek) return Ty::Bajtok();
        if (name == "atom" && !rek) return Ty::Atom();
    } else if (pth.size() == 2 && bpf_alias(pth[0])) {
        const string& name = pth[1];
        if (name == "Xdp") return Ty::BpfKornyezet(BpfKorny::Xdp);
        if (name == "Tracepoint") return Ty::BpfKornyezet(BpfKorny::Tracepoint);
        if (name == "Lsm") return Ty::BpfKornyezet(BpfKorny::Lsm);
        if (name == "Utemezo") return Ty::BpfKornyezet(BpfKorny::Utemezo);
        if (name == "Ut") return Ty::BpfUt();
        throw CompileError(t.pos, "ismeretlen típus: 'bpf." + name + "' (létezik: bpf.Xdp, bpf.Tracepoint, bpf.Lsm, bpf.Utemezo, bpf.Ut, bpf.Gyuru[T])");
    } else if (pth.size() == 2) {
        sym = lookup_qualified(imports, pth[0], pth[1], t.pos);
    }
    if (sym && sym->k == SymK::Record) return Ty::Record(sym->id, records[sym->id].name);
    if (sym && sym->k == SymK::GenRecord) {
        vector<string> ints(gen_records[sym->id].ast->tipus_parameterek.size(), "int");
        throw CompileError(t.pos, "a(z) '" + join(pth, ".") + "' generikus rekord: add meg a típusparamétereit, pl. " + join(pth, ".") + "[" + join(ints, ", ") + "]");
    }
    if (sym && sym->k == SymK::Enum) return Ty::Enum(sym->id, enums[sym->id].name);
    throw CompileError(t.pos, "ismeretlen típus: '" + join(pth, ".") + "' (beépítettek: int, float, bool, string, [T]; vagy rekord)");
}

// A sablon egy típusa (`te`) és egy tényleges típus egyesítése. Hiba: a szöveg (nullopt = rendben).
optional<string> Checker::egyesit(const TypeExpr& te, const Ty& t, const vector<string>& tparams, TyMap& subst) {
    if (t.k == TyK::Unknown) return std::nullopt;
    auto contains = [&](const string& n) { return std::find(tparams.begin(), tparams.end(), n) != tparams.end(); };
    if (te.kind == TEK::Named && te.path.size() == 1 && contains(te.path[0])) {
        auto it = subst.find(te.path[0]);
        if (it != subst.end()) {
            if (it->second != t)
                return "a(z) '" + te.path[0] + "' típusparaméter itt '" + t.name() + "' lenne, de egy korábbi argumentum szerint '" + it->second.name() + "'";
            return std::nullopt;
        }
        subst[te.path[0]] = t;
        return std::nullopt;
    }
    if (te.kind == TEK::List && t.k == TyK::List) return egyesit(*te.a, t.a[0], tparams, subst);
    if (te.kind == TEK::Map && t.k == TyK::Map) {
        if (auto e = egyesit(*te.a, t.a[0], tparams, subst)) return e;
        return egyesit(*te.b, t.a[1], tparams, subst);
    }
    if (te.kind == TEK::Fn && t.k == TyK::Fn && te.args.size() == t.a.size()) {
        for (size_t i = 0; i < te.args.size(); i++)
            if (auto e = egyesit(te.args[i], t.a[i], tparams, subst)) return e;
        if (te.b) return egyesit(*te.b, t.ret(), tparams, subst);
        return std::nullopt;
    }
    if (te.kind == TEK::Fallible && te.a && t.k == TyK::Fallible) return egyesit(*te.a, t.a[0], tparams, subst);
    if (te.kind == TEK::Tuple && t.k == TyK::Tuple && te.args.size() == t.a.size()) {
        for (size_t i = 0; i < te.args.size(); i++)
            if (auto e = egyesit(te.args[i], t.a[i], tparams, subst)) return e;
        return std::nullopt;
    }
    if (te.kind == TEK::Applied) {
        if (te.path.size() == 1 && te.path[0] == "Task" && t.k == TyK::Task && te.args.size() == 1) return egyesit(te.args[0], t.a[0], tparams, subst);
        if (te.path.size() == 1 && te.path[0] == "Csatorna" && t.k == TyK::Csatorna && te.args.size() == 1) return egyesit(te.args[0], t.a[0], tparams, subst);
        if (t.k == TyK::Record) {
            auto it = peldany_rekord_info.find(t.id);
            if (it != peldany_rekord_info.end()) {
                auto targs = it->second.second;
                for (size_t i = 0; i < te.args.size() && i < targs.size(); i++)
                    if (auto e = egyesit(te.args[i], targs[i], tparams, subst)) return e;
            }
        }
    }
    return std::nullopt;
}

// Generikus rekord példánya a típusargumentumokkal (gyorsítótárazva).
RecordId Checker::rekord_peldany(size_t gi, vector<Ty> args, Pos pos) {
    GenRec g = gen_records[gi];
    const auto& tparams = g.ast->tipus_parameterek;
    if (args.size() != tparams.size())
        throw CompileError(pos, "a(z) '" + g.ast->name + "' rekordnak " + std::to_string(tparams.size()) + " típusparamétere van, nem " + std::to_string(args.size()));
    megkotes_ellenoriz(tparams, g.ast->megkotesek, args, g.ast->name, pos);
    string nev = g.ast->name + "[" + join_ty(args) + "]";
    string symbol = infos[g.modul].name + "." + nev;
    auto it = rekord_peldanyok.find(symbol);
    if (it != rekord_peldanyok.end()) return it->second;
    RecordId id = records.size();
    records.push_back(TRecord{symbol, nev, {}, false, false});
    record_module.push_back(g.modul);
    rekord_peldanyok[symbol] = id;
    peldany_rekord_info[id] = {gi, args};
    TyMap tp;
    for (size_t i = 0; i < tparams.size(); i++) tp[tparams[i]] = args[i];
    auto imports = importok[g.modul];
    vector<std::pair<string, Ty>> fields;
    std::set<string> seen;
    for (auto& f : g.ast->fields) {
        if (!seen.insert(f.name).second) throw CompileError(f.pos, "ismétlődő mezőnév: '" + f.name + "'").modulban(g.modul);
        Ty ty;
        try { ty = resolve_type_p(g.modul, *imports, f.ty, tp); }
        catch (CompileError& e) { throw e.modulban(g.modul); }
        fields.emplace_back(f.name, std::move(ty));
    }
    records[id].fields = std::move(fields);
    return id;
}

// Generikus függvény példánya a típusargumentumokkal: a törzs a sablon moduljában ellenőrződik.
FnPeldany Checker::fn_peldany(size_t gi, vector<Ty> args) {
    GenFn g = gen_fns[gi];
    string symbol = g.symbol + "[" + join_ty(args) + "]";
    auto it = fn_peldanyok.find(symbol);
    if (it != fn_peldanyok.end()) return it->second;
    TyMap tp;
    for (size_t i = 0; i < g.ast->tipus_parameterek.size() && i < args.size(); i++) tp[g.ast->tipus_parameterek[i]] = args[i];
    auto imports = importok[g.modul];
    vector<Ty> params;
    Ty ret = Ty::Void();
    try {
        for (auto& p : g.ast->params) params.push_back(resolve_type_p(g.modul, *imports, p.ty, tp));
        if (g.ast->ret) ret = resolve_type_p(g.modul, *imports, *g.ast->ret, tp);
    } catch (CompileError& e) { throw e.modulban(g.modul); }
    FnPeldany peldany{symbol, params, ret, g.ast->is_async};
    // előbb a gyorsítótárba: a rekurzív hívás már a kész példányt találja
    fn_peldanyok[symbol] = peldany;
    FnInfo info;
    info.symbol = symbol;
    info.params = params;
    info.ret = ret;
    info.is_public = g.ast->is_public;
    info.is_async = g.ast->is_async;
    FnChecker checker(this, g.modul, imports.get(), symbol, ret, false);
    checker.tp = tp;
    checker.can_await = g.ast->is_async;
    std::pair<TFunction, vector<TFunction>> res;
    try { res = checker.function(*g.ast, info); }
    catch (CompileError& e) {
        if (!e.modul) e.msg = e.msg + " (a(z) '" + rovid(symbol) + "' példányában)";
        throw e.modulban(g.modul);
    }
    peldany_fuggvenyek.push_back(std::move(res.first));
    for (auto& l : res.second) peldany_fuggvenyek.push_back(std::move(l));
    return peldany;
}

// Konstans vagy modulváltozó kezdőértékének kiszámítása fordításkor.
ConstVal Checker::const_value(size_t mi, const Imports& imports, const Binding& b, bool is_const) {
    FnChecker checker(this, mi, &imports, "", Ty::Void(), true);
    optional<Ty> ann;
    if (b.ty) ann = resolve_type(mi, imports, *b.ty);
    TExpr v = checker.value_expect(b.value, ann ? &*ann : nullptr);
    if (ann) expect(v, *ann, b.value.pos);
    try { return fold(v); }
    catch (StrHiba& e) {
        const char* what = is_const ? "a konstans értéke" : "a modulváltozó kezdőértéke";
        throw CompileError(b.value.pos, string(what) + ": " + e.msg);
    }
}

// Modulszintű név feloldása egy modulban: saját elem vagy előtag nélkül importált név.
const Symbol* Checker::lookup_unqualified(size_t mi, const Imports& imports, const string& name) {
    auto it = infos[mi].symbols.find(name);
    if (it != infos[mi].symbols.end()) return &it->second;
    auto n = imports.names.find(name);
    if (n != imports.names.end() && !n->second.builtin) {
        auto& syms = infos[n->second.module].symbols;
        auto j = syms.find(name);
        if (j != syms.end()) return &j->second;
    }
    return nullptr;
}

// `modul.nev` feloldása; nullptr, ha a modul beépített.
const Symbol* Checker::lookup_qualified(const Imports& imports, const string& module, const string& name, Pos pos) {
    auto a = imports.aliases.find(module);
    if (a == imports.aliases.end()) throw CompileError(pos, "ismeretlen modul: '" + module + "' (importáld: use " + module + ")");
    if (a->second.builtin) return nullptr;
    ModuleInfo& info = infos[a->second.module];
    auto it = info.symbols.find(name);
    if (it == info.symbols.end()) throw CompileError(pos, "a(z) '" + info.name + "' modulban nincs '" + name + "' nevű elem");
    if (!it->second.pub()) throw private_error(name, info.name, pos);
    return &it->second;
}
