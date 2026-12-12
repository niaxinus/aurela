// Típusellenőrző, 6. rész: match, minták, bájtsor-létrehozás, védett indítás.
#include "typeck_int.hpp"

namespace {
TExpr egyenlo(TExpr a, TExpr b, size_t line) { return binop_expr(BinOp::Eq, std::move(a), std::move(b), Ty::Bool(), line); }
TStmt ki_bool(LocalId j, bool igaz) { return store_local(j, Ty::Bool(), bool_lit(igaz)); }
TStmt if_egy(TExpr c, vector<TStmt> b) {
    TStmt s; s.kind = TSK::If; s.branches.emplace_back(std::move(c), std::move(b)); return s;
}
}

// `match`: a vizsgált érték egy rejtett változóba kerül, az ágak if-láncra fordulnak.
// 3.5: atom és ennes is illeszthető (ennes-minta, benne kötéssel), és az ágnak lehet őrfeltétele
// (`minta when feltétel =>`). Őrfeltételnél rejtett jelzővel fordul:
// `if not jelzo and teszt { kötések; if őr { jelzo = true; törzs } }`.
TStmt FnChecker::match_stmt(const Expr& value, const vector<MatchArm>& arms, Pos pos) {
    TExpr v = value_expect(value, nullptr);
    Ty ty = v.ty;
    optional<size_t> enum_id;
    switch (ty.k) {
        case TyK::Enum: enum_id = ty.id; break;
        case TyK::Int: case TyK::Str: case TyK::Bool: case TyK::Fixed: case TyK::Atom: case TyK::Tuple: break;
        default:
            throw CompileError(value.pos, "match felsorolt típuson, egész számon, szövegen, logikai értéken, atomon vagy ennesen lehet, nem '" + ty.name() + "'-n");
    }
    LocalId tmp = hidden_local("__match", ty);
    vector<TStmt> eleje;
    eleje.push_back(store_local(tmp, ty, std::move(v)));
    bool van_or = false;
    for (auto& a : arms) if (a.guard) van_or = true;
    optional<LocalId> jelzo;
    if (van_or) jelzo = hidden_local("__illeszkedett", Ty::Bool());
    if (jelzo) eleje.push_back(ki_bool(*jelzo, false));
    vector<std::pair<TExpr, vector<TStmt>>> agak;
    optional<vector<TStmt>> maradek;
    std::set<size_t> latott;
    for (auto& arm : arms) {
        auto& minta_lista = arm.patterns;
        if (maradek) throw CompileError(minta_lista[0].pos, "a '_' ág után nem állhat több ág (sosem futna)");
        optional<TExpr> feltetel;
        vector<std::tuple<string, Pos, TExpr>> kotesek;
        bool vadkartya = false;
        for (auto& p : minta_lista) {
            TExpr hozzaferes = lokal(tmp, ty);
            auto [c, mindig] = minta(p, std::move(hozzaferes), enum_id, true, minta_lista.size() > 1, arm.guard ? nullptr : &latott, kotesek);
            if (mindig) vadkartya = true;
            if (c) {
                if (!feltetel) feltetel = std::move(*c);
                else feltetel = binop_expr(BinOp::Or, std::move(*feltetel), std::move(*c), Ty::Bool(), 0);
            }
        }
        // a mindig illeszkedő minta (`_`, puszta kötés) a többit is lefedi
        if (vadkartya) feltetel = std::nullopt;
        scopes.emplace_back();
        vector<TStmt> test;
        for (auto& [nev, bpos, ertek] : kotesek) {
            Ty mty = ertek.ty;
            LocalId id = declare(nev, mty, bpos);
            test.push_back(store_local(id, mty, std::move(ertek)));
        }
        optional<TExpr> orr;
        if (arm.guard) {
            top_level = false;
            TExpr gv = value_expect(*arm.guard, &(const Ty&)Ty::Bool());
            expect(gv, Ty::Bool(), arm.guard->pos);
            orr = std::move(gv);
        }
        vector<TStmt> blokk;
        for (auto& s : arm.body) blokk.push_back(statement(s));
        scopes.pop_back();
        if (!jelzo) {
            for (auto& s : blokk) test.push_back(std::move(s));
            if (!feltetel) maradek = std::move(test);
            else agak.emplace_back(std::move(*feltetel), std::move(test));
        } else {
            // őrfeltételes lefordítás: minden ág külön if, a jelző zárja ki a többit
            LocalId j = *jelzo;
            vector<TStmt> torzs;
            torzs.push_back(ki_bool(j, true));
            for (auto& s : blokk) torzs.push_back(std::move(s));
            if (orr) test.push_back(if_egy(std::move(*orr), std::move(torzs)));
            else for (auto& s : torzs) test.push_back(std::move(s));
            TExpr nem_volt = wrap1(XK::Unary, Ty::Bool(), lokal(j, Ty::Bool()));
            nem_volt.unop = UnOp::Not;
            TExpr f = feltetel ? binop_expr(BinOp::And, std::move(nem_volt), std::move(*feltetel), Ty::Bool(), 0) : std::move(nem_volt);
            eleje.push_back(if_egy(std::move(f), std::move(test)));
            if (vadkartya && !arm.guard) maradek = vector<TStmt>{};
        }
    }
    if (!maradek) {
        if (enum_id) {
            const TEnum& en = program->enums[*enum_id];
            string hianyzo;
            bool van = false;
            for (size_t i = 0; i < en.variants.size(); i++) {
                if (latott.count(i)) continue;
                if (van) hianyzo += ", ";
                hianyzo += en.variants[i].name;
                van = true;
            }
            if (van) {
                string or_megj = van_or ? " – az őrfeltételes (when) ág nem számít bele" : "";
                throw CompileError(pos, "a match nem teljes: hiányzik: " + hianyzo + " (vagy egy _ ág)" + or_megj);
            }
        } else {
            string mi = ty.k == TyK::Atom ? "a többi atomra" : ty.k == TyK::Tuple ? "a többi ennesre" : "a többi értékre";
            string or_megj = van_or ? "; az őrfeltételes (when) ág nem számít bele" : "";
            throw CompileError(pos, "a match nem teljes: egy '_' ág kell (" + mi + ")" + or_megj);
        }
    }
    if (!jelzo) {
        if (agak.empty()) { if (maradek) for (auto& s : *maradek) eleje.push_back(std::move(s)); }
        else {
            TStmt s; s.kind = TSK::If; s.branches = std::move(agak);
            if (maradek) s.else_body = std::move(*maradek);
            eleje.push_back(std::move(s));
        }
    }
    return if_egy(bool_lit(true), std::move(eleje));
}

// Egy minta illesztése a `hozzaferes` értékre: (feltétel – üres, ha nincs mit vizsgálni; mindig illeszkedik-e).
std::pair<optional<TExpr>, bool> FnChecker::minta(const Pattern& p, TExpr hozzaferes, optional<size_t> enum_id, bool felso, bool tobb,
                                                  std::set<size_t>* latott, vector<std::tuple<string, Pos, TExpr>>& kotesek) {
    Ty ty = hozzaferes.ty;
    auto kot = [&](const string& nev, Pos bpos, TExpr ertek) {
        if (tobb) throw CompileError(bpos, "a '|'-vel összekapcsolt minták nem köthetnek neveket");
        for (auto& k : kotesek) if (std::get<0>(k) == nev) throw CompileError(bpos, "a(z) '" + nev + "' név kétszer szerepel a mintában");
        kotesek.emplace_back(nev, bpos, std::move(ertek));
    };
    auto alap = [&](const Ty& t) { return t.k == TyK::Int || t.k == TyK::Str || t.k == TyK::Bool || t.k == TyK::Fixed || t.k == TyK::Atom; };
    switch (p.kind) {
        case PK::Wild: return {std::nullopt, true};
        case PK::Lit: {
            if (enum_id) throw CompileError(p.pos, "a '" + ty.name() + "' típusú értéknél a minta változat legyen");
            if (!alap(ty)) throw CompileError(p.pos, "a(z) '" + ty.name() + "' típusú elemre nem illeszthető literál");
            top_level = false;
            TExpr lv = value_expect(*p.lit, &ty);
            expect(lv, ty, p.lit->pos);
            return {egyenlo(std::move(hozzaferes), std::move(lv), p.pos.line), false};
        }
        case PK::Name: {
            const string& n = p.name;
            // ennesben: felsorolt változat, ha az elem típusában van ilyen; különben kötés
            if (enum_id) {
                for (auto& vv : program->enums[*enum_id].variants) {
                    if (vv.name == n) {
                        Pattern v; v.kind = PK::Variant; v.pos = p.pos; v.path = {n};
                        return minta(v, std::move(hozzaferes), enum_id, felso, tobb, latott, kotesek);
                    }
                }
            }
            kot(n, p.pos, std::move(hozzaferes));
            return {std::nullopt, true};
        }
        case PK::Tuple: {
            if (ty.k != TyK::Tuple) throw CompileError(p.pos, "ennes-minta '" + ty.name() + "' típusú értékre nem illeszthető");
            vector<Ty> tagok = ty.a;
            if (tagok.size() != p.elems.size())
                throw CompileError(p.pos, "az ennesnek " + std::to_string(tagok.size()) + " eleme van, a mintának " + std::to_string(p.elems.size()));
            optional<TExpr> feltetel;
            bool mindig = true;
            for (size_t i = 0; i < p.elems.size(); i++) {
                TExpr elem(XK::Field, tagok[i]); elem.x = Box<TExpr>(hozzaferes); elem.id = i;
                optional<size_t> eid;
                if (tagok[i].k == TyK::Enum) eid = tagok[i].id;
                auto [c, m] = minta(p.elems[i], std::move(elem), eid, false, tobb, nullptr, kotesek);
                mindig = mindig && m;
                if (c) {
                    if (!feltetel) feltetel = std::move(*c);
                    else feltetel = binop_expr(BinOp::And, std::move(*feltetel), std::move(*c), Ty::Bool(), 0);
                }
            }
            return {std::move(feltetel), mindig};
        }
        case PK::Variant: {
            const auto& path = p.path;
            const auto& binds = p.binds;
            if (!enum_id) {
                // felső szinten nem felsorolt értéknél a puszta név kötés (`n when n > 0 =>`)
                if (felso && path.size() == 1 && binds.empty() && (alap(ty) || ty.k == TyK::Tuple)) {
                    kot(path[0], p.pos, std::move(hozzaferes));
                    return {std::nullopt, true};
                }
                throw CompileError(p.pos, "a(z) '" + ty.name() + "' típusú értéknél a minta literál vagy _ legyen");
            }
            const TEnum& en = program->enums[*enum_id];
            const string& nev = path.back();
            auto join = [&]() { string s; for (size_t i = 0; i < path.size(); i++) { if (i) s += "."; s += path[i]; } return s; };
            if (path.size() > 1 && path[path.size() - 2] != en.name)
                throw CompileError(p.pos, "a minta a(z) '" + en.name + "' típus változata legyen, nem '" + join() + "'");
            size_t idx = en.variants.size();
            for (size_t i = 0; i < en.variants.size(); i++) if (en.variants[i].name == nev) { idx = i; break; }
            if (idx == en.variants.size()) {
                string nevek;
                for (size_t i = 0; i < en.variants.size(); i++) { if (i) nevek += ", "; nevek += en.variants[i].name; }
                throw CompileError(p.pos, "a(z) '" + en.name + "' típusnak nincs '" + nev + "' változata (változatai: " + nevek + ")");
            }
            if (latott && !latott->insert(idx).second)
                throw CompileError(p.pos, "a(z) '" + nev + "' változat már szerepelt egy korábbi ágban");
            const auto mezok = en.variants[idx].fields;
            if (!binds.empty()) {
                if (binds.size() != mezok.size())
                    throw CompileError(p.pos, "a(z) '" + nev + "' változatnak " + std::to_string(mezok.size()) + " mezője van, a minta " + std::to_string(binds.size()) + " nevet köt");
                for (size_t i = 0; i < binds.size(); i++) {
                    if (binds[i].first != "_") {
                        TExpr ertek(XK::Field, mezok[i].second); ertek.x = Box<TExpr>(hozzaferes); ertek.id = i + 1;
                        kot(binds[i].first, binds[i].second, std::move(ertek));
                    }
                }
            }
            TExpr cimke(XK::Field, Ty::Int()); cimke.x = Box<TExpr>(std::move(hozzaferes)); cimke.id = 0;
            TExpr szam(XK::Int, Ty::Int()); szam.i = (int64_t)idx;
            return {egyenlo(std::move(cimke), std::move(szam), p.pos.line), false};
        }
    }
    throw CompileError(p.pos, "ismeretlen minta");
}

// `bajtok()`, `bajtok("szöveg")`, `bajtok([1, 2])`, `bajtok(n)` (n nulla bájt)
TExpr FnChecker::bajtok_letrehoz(const vector<Arg>& args, Pos pos) {
    auto line = [&]() { return int_expr((int64_t)pos.line); };
    auto hivas = [&](const char* func, vector<TExpr> a) { return rt_call(func, std::move(a), Ty::Bajtok()); };
    if (args.empty()) return hivas("bajtok_nullak", {int_expr(0), line()});
    if (args.size() == 1) {
        const Arg& a = args[0];
        Ty vart = Ty::List(u8_ty());
        TExpr v = value_expect(*a.value, &vart);
        switch (v.ty.k) {
            case TyK::Bajtok: return v;
            case TyK::Str: return hivas("bajtok_szovegbol", {std::move(v)});
            case TyK::Int: return hivas("bajtok_nullak", {std::move(v), line()});
            case TyK::List:
                if (v.ty.a[0].k == TyK::Int || v.ty.a[0] == u8_ty()) return hivas("bajtok_listabol", {std::move(v), line()});
                [[fallthrough]];
            default:
                throw CompileError(a.value->pos, "a bájtsor szövegből, [u8] / [int] listából vagy hosszból (int) készülhet, nem '" + v.ty.name() + "'-ből");
        }
    }
    throw CompileError(pos, "a 'bajtok' legfeljebb 1 argumentumot vár");
}

// `rendszer.vedett(munka(x))`: az async hívás feladata védetten indul.
TExpr FnChecker::vedett(const vector<Arg>& args, const string& full, Pos pos) {
    if (args.size() != 1) throw CompileError(pos, "a(z) '" + full + "' 1 argumentumot vár (egy async függvény hívását)");
    TExpr v = value_expect(*args[0].value, nullptr);
    if (v.kind != XK::Spawn || v.vedett)
        throw CompileError(args[0].value->pos, "a(z) '" + full + "' egy async függvény hívását várja, pl. " + full + "(munka(x)) – a feladatnak védetten kell indulnia");
    Ty inner = v.ty.a[0];
    int64_t mod_;
    Ty eredmeny;
    switch (inner.k) {
        case TyK::Fallible:
            if (inner.a[1].k != TyK::Str)
                throw CompileError(pos, "a " + full + " csak szöveges hibájú (T!) függvénnyel használható, ez '" + inner.a[1].name() + "' hibát ad");
            mod_ = 0; eredmeny = inner; break;
        case TyK::Void: mod_ = 1; eredmeny = Ty::hibas(Ty::Void()); break;
        case TyK::Int: mod_ = 2; eredmeny = Ty::hibas(Ty::Int()); break;
        case TyK::Float: mod_ = 3; eredmeny = Ty::hibas(Ty::Float()); break;
        case TyK::Bool: mod_ = 4; eredmeny = Ty::hibas(Ty::Bool()); break;
        default: mod_ = 5; eredmeny = Ty::hibas(inner); break;
    }
    v.ty = Ty::Task(eredmeny);
    v.vedett = mod_;
    return v;
}
