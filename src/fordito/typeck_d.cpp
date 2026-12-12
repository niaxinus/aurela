// Típusellenőrző, 8. rész: szabad segédfüggvények (típusok, műveletek, konstansszámítás, vezérlésfolyam-vizsgálat).
#include <cmath>
#include <limits>
#include "token.hpp"
#include "typeck_int.hpp"

// Szerepel-e nyers mutató a típusban (a nyilvános felületen tilos).
bool tartalmaz_mutatot(const Ty& t) {
    switch (t.k) {
        case TyK::Mutato: return true;
        case TyK::List: case TyK::Task: return tartalmaz_mutatot(t.a[0]);
        case TyK::Fallible: return tartalmaz_mutatot(t.a[0]) || tartalmaz_mutatot(t.a[1]);
        case TyK::Map: return tartalmaz_mutatot(t.a[0]) || tartalmaz_mutatot(t.a[1]);
        case TyK::Fn: {
            for (auto& p : t.a) if (tartalmaz_mutatot(p)) return true;
            return tartalmaz_mutatot(t.ret());
        }
        default: return false;
    }
}

CompileError mutato_kifele(Pos pos) {
    return CompileError(pos, "nyers mutató nem lehet a nyilvános felület része: a 'pub' függvény és rekord kifelé biztonságos típusokat adjon (bajtok, string, számok)");
}

// Egy kifejezésként leírt típusnév (`csatorna[int]`, `csatorna[geo.Pont]`, `csatorna[[int]]`).
optional<TypeExpr> kifejezes_tipusa(const Expr& e) {
    TypeExpr t;
    t.pos = e.pos;
    switch (e.kind) {
        case EK::Name: t.kind = TEK::Named; t.path = {e.s}; return t;
        case EK::Field: {
            auto b = kifejezes_tipusa(*e.x);
            if (!b || b->kind != TEK::Named) return std::nullopt;
            t.kind = TEK::Named; t.path = b->path; t.path.push_back(e.s);
            return t;
        }
        case EK::List: {
            if (e.list.size() != 1) return std::nullopt;
            auto in = kifejezes_tipusa(e.list[0]);
            if (!in) return std::nullopt;
            t.kind = TEK::List; t.a = Box<TypeExpr>(std::move(*in));
            return t;
        }
        default: return std::nullopt;
    }
}

TExpr int_expr(int64_t v) { TExpr e(XK::Int, Ty::Int()); e.i = v; return e; }

string bpf_map_hiba(const string& nev) {
    return "a(z) '" + nev + "' BPF-map: elérése m[k], m[k] = v, m.van(k), m.torol(k) és m.kulcsok() (más használat nem lehet)";
}

// A sched_ext (kísérleti) támogatott visszahívásai (a `struct sched_ext_ops` tagjai).
const vector<string> SCX_VISSZAHIVASOK = {"select_cpu", "enqueue", "dequeue", "dispatch", "tick", "runnable", "running", "stopping",
                                          "quiescent", "init_task", "exit_task", "enable", "disable", "init", "exit"};

// A BPF-környezet metódusai.
Callee bpf_metodus(BpfKorny k, TExpr recv, const string& name, Pos pos) {
    auto fix = [](uint32_t bits, bool sg) { FixInt f; f.bits = bits; f.is_signed = sg; return Ty::Fixed(f); };
    BpfOp op; Ty ret; bool mezo = false; bool ok = true;
    auto mz = [&](uint32_t bajt, bool ej, Ty t) { op.k = BpfOpK::Mezo; op.n = bajt; op.b = ej; ret = std::move(t); mezo = true; };
    if (k == BpfKorny::Xdp && name == "hossz") { op.k = BpfOpK::Hossz; ret = Ty::Int(); }
    else if (k == BpfKorny::Xdp && name == "felulet") { op.k = BpfOpK::Felulet; ret = Ty::Int(); }
    else if (k == BpfKorny::Tracepoint && name == "u64") mz(8, false, fix(64, false));
    else if (k == BpfKorny::Tracepoint && name == "u32") mz(4, false, fix(32, false));
    else if (k == BpfKorny::Tracepoint && name == "i32") mz(4, true, fix(32, true));
    else if (k == BpfKorny::Tracepoint && name == "u16") mz(2, false, fix(16, false));
    else if (k == BpfKorny::Tracepoint && name == "u8") mz(1, false, fix(8, false));
    else if (k == BpfKorny::Tracepoint && name == "i64") mz(8, true, Ty::Int());
    else if (k == BpfKorny::Lsm && name == "arg") { op.k = BpfOpK::Arg; op.n = 0; ret = fix(64, false); mezo = true; }
    else if (k == BpfKorny::Lsm && name == "utvonal") { op.k = BpfOpK::Utvonal; op.n = 0; ret = Ty::BpfUt(); mezo = true; }
    else if (k == BpfKorny::Utemezo && name == "arg") { op.k = BpfOpK::Arg; op.n = 0; ret = fix(64, false); mezo = true; }
    else if (k == BpfKorny::Utemezo && name == "globalis_sorba") { op.k = BpfOpK::ScxSorba; op.b = false; ret = Ty::Void(); }
    else if (k == BpfKorny::Utemezo && name == "helyi_sorba") { op.k = BpfOpK::ScxSorba; op.b = true; ret = Ty::Void(); }
    else ok = false;
    if (!ok) {
        const char* van = "";
        switch (k) {
            case BpfKorny::Xdp: van = "hossz(), felulet(); a fejlécek: Rekord.olvas(cs, eltolas)"; break;
            case BpfKorny::Tracepoint: van = "u8(e), u16(e), u32(e), i32(e), u64(e), i64(e) – e a mező eltolása"; break;
            case BpfKorny::Lsm: van = "arg(i) – a horog i. argumentuma, utvonal(i) – az i. argumentum (struct file *) útvonala"; break;
            case BpfKorny::Utemezo: van = "arg(i) – a visszahívás i. argumentuma, globalis_sorba(), helyi_sorba() – az enqueue-ban"; break;
        }
        throw CompileError(pos, string("a(z) '") + bpf_korny_nev(k) + "' típusnak nincs '" + name + "' metódusa (van: " + van + ")");
    }
    Callee c; c.k = CK::Bpf; c.bop = op; c.recv = std::move(recv); c.ty = std::move(ret); c.mezo = mezo;
    return c;
}

Ty u8_ty() { FixInt f; f.bits = 8; f.is_signed = false; return Ty::Fixed(f); }

// A packed record natív olvasója: `Nev.olvas(adat: bajtok, i: int) -> Nev!`. A mezők hálózati (big-endian)
// bájtsorrendben, egymás után állnak; ha a rekord nem fér bele, hiba.
TFunction packed_olvaso(const TRecord& rec, RecordId rid) {
    auto adat = [] { return lokal(0, Ty::Bajtok()); };
    auto i = [] { return lokal(1, Ty::Int()); };
    auto bin = [](BinOp op, TExpr a, TExpr b, Ty ty) { return binop_expr(op, std::move(a), std::move(b), std::move(ty), 0); };
    auto str_ = [](const string& s) { TExpr e(XK::Str, Ty::Str()); e.s = s; return e; };
    auto szoveg = [](TExpr e) { return wrap1(XK::Cast, Ty::Str(), std::move(e)); };
    auto hossz = [&] { return wrap1(XK::Len, Ty::Int(), adat()); };
    int64_t meret = rec.meret();
    Ty rec_ty = Ty::Record(rid, rec.name);
    Ty ret = Ty::hibas(rec_ty);

    // i < 0 or i > len(adat) - meret
    TExpr rossz = bin(BinOp::Or, bin(BinOp::Lt, i(), int_expr(0), Ty::Bool()),
                      bin(BinOp::Gt, i(), bin(BinOp::Sub, hossz(), int_expr(meret), Ty::Int()), Ty::Bool()), Ty::Bool());
    TExpr uzenet = str_("a(z) " + rec.name + " (" + std::to_string(meret) + " bájt) nem fér el a bájtsorban a(z) ");
    uzenet = bin(BinOp::Add, std::move(uzenet), szoveg(i()), Ty::Str());
    uzenet = bin(BinOp::Add, std::move(uzenet), str_(". bájttól (a hossz: "), Ty::Str());
    uzenet = bin(BinOp::Add, std::move(uzenet), szoveg(hossz()), Ty::Str());
    uzenet = bin(BinOp::Add, std::move(uzenet), str_(")"), Ty::Str());
    TStmt hiba; hiba.kind = TSK::Return; hiba.has_e = true; hiba.e = Box<TExpr>(wrap1(XK::MakeErr, ret, std::move(uzenet)));

    vector<TExpr> mezok;
    int64_t eltolas = 0;
    for (auto& [nev, t] : rec.fields) {
        (void)nev;
        FixInt f = t.fix;
        TExpr hely = bin(BinOp::Add, i(), int_expr(eltolas), Ty::Int());
        mezok.push_back(rt_call("bajtok_mezo", {adat(), std::move(hely), int_expr((int64_t)f.bits / 8), int_expr(f.is_signed ? 1 : 0)}, t));
        eltolas += f.bits / 8;
    }
    TExpr ertek(XK::Record, rec_ty); ertek.id = rid; ertek.args = std::move(mezok);
    TStmt ok; ok.kind = TSK::Return; ok.has_e = true; ok.e = Box<TExpr>(wrap1(XK::MakeOk, ret, std::move(ertek)));
    TFunction f;
    f.symbol = rec.symbol + ".olvas";
    f.params = {0, 1};
    f.locals = {Local{"adat", Ty::Bajtok()}, Local{"i", Ty::Int()}};
    f.ret = ret;
    TStmt ifs; ifs.kind = TSK::If; ifs.branches.emplace_back(std::move(rossz), vector<TStmt>{std::move(hiba)});
    f.body.push_back(std::move(ifs));
    f.body.push_back(std::move(ok));
    return f;
}

// A bájtsor metódusai: (futtatókörnyezeti függvény, paraméterek, eredmény, kell-e a sorszám).
optional<BajtokMethod> bajtok_method(const string& name) {
    auto fix = [](uint32_t bits) { FixInt f; f.bits = bits; f.is_signed = false; return Ty::Fixed(f); };
    using B = BajtokMethod;
    if (name == "szelet") return B{"bajtok_szelet", {Ty::Int(), Ty::Int()}, Ty::Bajtok(), false};
    if (name == "szoveg") return B{"bajtok_szoveg", {}, Ty::hibas(Ty::Str()), false};
    if (name == "lista") return B{"bajtok_lista", {}, Ty::List(u8_ty()), false};
    if (name == "hex") return B{"bajtok_hex", {}, Ty::Str(), false};
    if (name == "keres") return B{"bajtok_keres", {Ty::Bajtok()}, Ty::Int(), false};
    if (name == "u16_be") return B{"bajtok_u16_be", {Ty::Int()}, fix(16), true};
    if (name == "u16_le") return B{"bajtok_u16_le", {Ty::Int()}, fix(16), true};
    if (name == "u32_be") return B{"bajtok_u32_be", {Ty::Int()}, fix(32), true};
    if (name == "u32_le") return B{"bajtok_u32_le", {Ty::Int()}, fix(32), true};
    if (name == "u64_be") return B{"bajtok_u64_be", {Ty::Int()}, fix(64), true};
    if (name == "u64_le") return B{"bajtok_u64_le", {Ty::Int()}, fix(64), true};
    return std::nullopt;
}

// Listametódusok (csak olvasók): függvény, paraméterek, eredmény, elemként átadott paraméterek maszkja.
optional<ListMethod> list_method(const string& name, const Ty& elem) {
    Ty list = Ty::List(elem);
    auto ok = [](const char* rt, vector<Ty> p, Ty r, uint32_t bits) { ListMethod m; m.rt = rt; m.params = std::move(p); m.ret = std::move(r); m.bits = bits; return m; };
    auto err = [](string msg) { ListMethod m; m.hiba = std::move(msg); return m; };
    if (name == "osszefuz") return elem.k == TyK::Str ? ok("list_join", {Ty::Str()}, Ty::Str(), 0) : err("az osszefuz csak stringlistán hívható");
    if (name == "rendez") {
        switch (elem.k) {
            case TyK::Int: case TyK::Float: case TyK::Bool: case TyK::Str: case TyK::Atom: case TyK::Fixed: case TyK::F32:
                return ok("list_sorted", {}, list, 0);
            default: return err("'" + elem.name() + "' elemű lista nem rendezhető");
        }
    }
    if (name == "megfordit") return ok("list_reversed", {}, list, 0);
    if (name == "tartalmaz") return ok("list_contains", {elem}, Ty::Bool(), 0b10);
    if (name == "keres") return ok("list_index", {elem}, Ty::Int(), 0b10);
    if (name == "szelet") return ok("list_slice", {Ty::Int(), Ty::Int()}, list, 0);
    return std::nullopt;
}

// Teljesíti-e a típus a beépített megkötést.
bool megkotes_teljesul(const string& megkotes, const Ty& t) {
    if (megkotes == "Szam") return szamtipus(t);
    if (megkotes == "Rendezheto") return szamtipus(t) || t.k == TyK::Str || t.k == TyK::Atom;
    if (megkotes == "Kulcs") return t.k == TyK::Int || t.k == TyK::Str || t.k == TyK::Bool || t.k == TyK::Fixed || t.k == TyK::Atom;
    return false;
}

// A típusargumentumok a megkötéseik szerint (a hívás vagy a rekordtípus helyén jelezve).
void megkotes_ellenoriz(const vector<string>& tparams, const vector<optional<NevPos>>& megk, const vector<Ty>& tys, const string& nev, Pos pos) {
    for (size_t i = 0; i < tparams.size() && i < megk.size() && i < tys.size(); i++) {
        if (!megk[i]) continue;
        const string& m = megk[i]->first;
        if (tys[i].k != TyK::Unknown && !megkotes_teljesul(m, tys[i])) {
            string leiras;
            for (auto& [n, l] : MEGKOTESEK) if (m == n) { leiras = l; break; }
            throw CompileError(pos, "a(z) '" + nev + "' " + tparams[i] + " típusparaméterének megkötése " + m + " (" + leiras + "), de '" + tys[i].name() + "' nem ilyen");
        }
    }
}

// Számtípus-e (az aritmetika és az összehasonlítás ezekre megy).
bool szamtipus(const Ty& t) { return t.k == TyK::Int || t.k == TyK::Float || t.k == TyK::Fixed || t.k == TyK::F32; }

// A várt típus, ha az egy fix szélességű szám (vagy annak T!-ja): a literálok ezt veszik fel.
optional<Ty> vart_szam(const Ty* expected) {
    if (!expected) return std::nullopt;
    if (expected->k == TyK::Fixed || expected->k == TyK::F32) return *expected;
    if (expected->k == TyK::Fallible && (expected->a[0].k == TyK::Fixed || expected->a[0].k == TyK::F32)) return expected->a[0];
    return std::nullopt;
}

// Szám literál (az előjeles is): a másik operandus típusát veheti fel.
bool szam_literal(const Expr& e) {
    if (e.kind == EK::Int || e.kind == EK::Float) return true;
    if (e.kind == EK::Unary && e.unop == UnOp::Neg) return e.x->kind == EK::Int || e.x->kind == EK::Float;
    return false;
}

// Egész literál értéke: a 64 bitet kitöltő hexadecimális / bináris literál a lexerben negatív i64-ként jön;
// fix típusnál ennek előjel nélküli értéke számít.
__int128 literal_ertek(int64_t v) { return v < 0 ? (__int128)(uint64_t)v : (__int128)v; }

static string i128_str(__int128 v) {
    if (v == 0) return "0";
    bool neg = v < 0;
    unsigned __int128 u = neg ? -(unsigned __int128)v : (unsigned __int128)v;
    string s;
    while (u) { s += (char)('0' + (int)(u % 10)); u /= 10; }
    if (neg) s += '-';
    return string(s.rbegin(), s.rend());
}

CompileError tartomany_hiba(Pos pos, __int128 ertek, FixInt f) {
    return CompileError(pos, "a(z) " + i128_str(ertek) + " nem fér el a(z) " + f.name() + " típusban (tartomány: " + i128_str(f.min()) + ".." + i128_str(f.max()) + ")");
}

void expect(const TExpr& v, const Ty& want, Pos pos) {
    if (v.ty == want) return;
    const Ty& g = v.ty;
    const char* hint = "";
    if (g.k == TyK::Task && g.a[0] == want) hint = " (az eredményhez: await ...)";
    else if (((g.k == TyK::Int || g.k == TyK::Fixed) && want.k == TyK::Fixed) || (g.k == TyK::Fixed && want.k == TyK::Int)) hint = " (átváltás kiírva, pl. u8(x) vagy int(x))";
    else if (g.k == TyK::Float && want.k == TyK::F32) hint = " (átváltás: f32(x))";
    else if (g.k == TyK::F32 && want.k == TyK::Float) hint = " (átváltás: float(x))";
    else if (g.k == TyK::Fallible && g.a[0] == want) hint = " (a hibát kezeld: try ... vagy ... else e => tartalék)";
    else if (g.k == TyK::Int && want.k == TyK::Float) hint = " (pl. 5.0 vagy float(x))";
    else if (g.k == TyK::Float && want.k == TyK::Int) hint = " (használd: int(x))";
    else if (want.k == TyK::Str) hint = " (használd: string(x))";
    throw CompileError(pos, "típushiba: '" + want.name() + "' várt, de '" + v.ty.name() + "' van" + hint);
}

// Kétoperandusú művelet eredménytípusa, vagy üres, ha a típusok nem megengedettek.
optional<Ty> binary_type(BinOp op, const Ty& l, const Ty& r) {
    if (l != r) return std::nullopt;
    switch (op) {
        case BinOp::Add:
            if (l.k == TyK::Str) return Ty::Str();
            if (l.k == TyK::Bajtok) return Ty::Bajtok();
            [[fallthrough]];
        case BinOp::Sub: case BinOp::Mul: case BinOp::Div: case BinOp::Mod:
            return szamtipus(l) ? optional<Ty>(l) : std::nullopt;
        case BinOp::WrapAdd: case BinOp::WrapSub: case BinOp::WrapMul:
            return (l.k == TyK::Int || l.k == TyK::Fixed) ? optional<Ty>(l) : std::nullopt;
        case BinOp::Eq: case BinOp::Ne:
            return !(l.k == TyK::Fn || l.k == TyK::Task || l.k == TyK::Fallible) ? optional<Ty>(Ty::Bool()) : std::nullopt;
        case BinOp::Lt: case BinOp::Le: case BinOp::Gt: case BinOp::Ge:
            return (szamtipus(l) || l.k == TyK::Str || l.k == TyK::Atom) ? optional<Ty>(Ty::Bool()) : std::nullopt;
        case BinOp::And: case BinOp::Or:
            return l.k == TyK::Bool ? optional<Ty>(Ty::Bool()) : std::nullopt;
    }
    return std::nullopt;
}

const char* op_symbol(BinOp op) {
    switch (op) {
        case BinOp::Add: return "+"; case BinOp::Sub: return "-"; case BinOp::Mul: return "*"; case BinOp::Div: return "/";
        case BinOp::Mod: return "%"; case BinOp::WrapAdd: return "+%"; case BinOp::WrapSub: return "-%"; case BinOp::WrapMul: return "*%";
        case BinOp::Eq: return "=="; case BinOp::Ne: return "!="; case BinOp::Lt: return "<"; case BinOp::Le: return "<=";
        case BinOp::Gt: return ">"; case BinOp::Ge: return ">="; case BinOp::And: return "and"; case BinOp::Or: return "or";
    }
    return "?";
}

bool compare(BinOp op, int ord) {
    switch (op) {
        case BinOp::Lt: return ord < 0;
        case BinOp::Le: return ord <= 0;
        case BinOp::Gt: return ord > 0;
        case BinOp::Ge: return ord >= 0;
        default: return false;
    }
}

// Fix szélességű egészek konstans művelete (a túlcsordulás itt fordítási hiba).
ConstVal fold_fix(BinOp op, __int128 a, __int128 b, FixInt f) {
    __int128 m = (__int128)1 << f.bits;
    auto korbe = [&](__int128 v) {
        __int128 x = v % m;
        if (x < 0) x += m;
        if (f.is_signed && x > f.max()) x -= m;
        return ConstVal::Fixed(f.tarolt(x), f);
    };
    auto ellenoriz = [&](__int128 v) {
        if (f.fits(v)) return ConstVal::Fixed(f.tarolt(v), f);
        throw StrHiba{"túlcsordulás: " + i128_str(v) + " nem fér el a(z) " + f.name() + " típusban"};
    };
    switch (op) {
        case BinOp::Add: return ellenoriz(a + b);
        case BinOp::Sub: return ellenoriz(a - b);
        case BinOp::Mul: return ellenoriz(a * b);
        case BinOp::WrapAdd: return korbe(a + b);
        case BinOp::WrapSub: return korbe(a - b);
        case BinOp::WrapMul: return korbe(a * b);
        case BinOp::Div: case BinOp::Mod:
            if (b == 0) throw StrHiba{"osztás nullával"};
            return ellenoriz(op == BinOp::Div ? a / b : a % b);
        case BinOp::Eq: return ConstVal::Bool(a == b);
        case BinOp::Ne: return ConstVal::Bool(a != b);
        default: return ConstVal::Bool(compare(op, a < b ? -1 : a > b ? 1 : 0));
    }
}

namespace {
int64_t sat_i64(double v) {
    if (std::isnan(v)) return 0;
    if (v >= 9223372036854775808.0) return std::numeric_limits<int64_t>::max();
    if (v <= -9223372036854775808.0) return std::numeric_limits<int64_t>::min();
    return (int64_t)v;
}
__int128 sat_i128(double v) {
    const double lim = 1.7e38;
    if (v >= lim) return (__int128)1 << 126;
    if (v <= -lim) return -((__int128)1 << 126);
    return (__int128)v;
}
}

// Konstans kifejezés kiszámítása (a típusellenőrzés után, így a típusok már helyesek). Hiba: StrHiba.
ConstVal fold(const TExpr& e) {
    using C = ConstVal;
    switch (e.kind) {
        case XK::Int: return e.ty.k == TyK::Fixed ? C::Fixed(e.i, e.ty.fix) : C::Int(e.i);
        case XK::Float: return e.ty.k == TyK::F32 ? C::F32(e.f) : C::Float(e.f);
        case XK::Bool: return C::Bool(e.b);
        case XK::Str: return C::Str(e.s);
        case XK::Static: return *e.cv;
        case XK::FnRef: return C::Func(e.s, e.ty);
        case XK::List: {
            vector<ConstVal> xs;
            for (auto& it : e.args) xs.push_back(fold(it));
            return C::List(e.ty.a[0], std::move(xs));
        }
        case XK::Map:
            if (e.pairs.empty()) return C::EmptyMap(e.ty.a[0], e.ty.a[1]);
            throw StrHiba{"nem számolható ki fordításkor"};
        case XK::Record: {
            vector<ConstVal> xs;
            for (auto& it : e.args) xs.push_back(fold(it));
            return C::Record(e.ty, std::move(xs));
        }
        case XK::Unary: {
            ConstVal v = fold(*e.x);
            if (e.unop == UnOp::Neg) {
                if (v.k == CVK::Int) {
                    if (v.i == std::numeric_limits<int64_t>::min()) throw StrHiba{"túlcsordulás"};
                    return C::Int(-v.i);
                }
                if (v.k == CVK::Float) return C::Float(-v.f);
                if (v.k == CVK::F32) return C::F32(-v.f);
                if (v.k == CVK::Fixed) {
                    __int128 n = -v.fix.ertek(v.i);
                    if (!v.fix.fits(n)) throw StrHiba{"túlcsordulás"};
                    return C::Fixed(v.fix.tarolt(n), v.fix);
                }
            } else if (v.k == CVK::Bool) return C::Bool(!v.b);
            throw StrHiba{"nem számolható ki fordításkor"};
        }
        case XK::Binary: {
            BinOp op = e.binop;
            ConstVal l = fold(*e.x), r = fold(*e.y);
            if (l.k == CVK::Fixed && r.k == CVK::Fixed) return fold_fix(op, l.fix.ertek(l.i), l.fix.ertek(r.i), l.fix);
            if (l.k == CVK::F32 && r.k == CVK::F32) {
                double a = l.f, b = r.f;
                auto k = [](double v) { return C::F32((double)(float)v); };
                switch (op) {
                    case BinOp::Add: return k(a + b);
                    case BinOp::Sub: return k(a - b);
                    case BinOp::Mul: return k(a * b);
                    case BinOp::Div: return k(a / b);
                    case BinOp::Mod: return k(std::fmod(a, b));
                    case BinOp::Eq: return C::Bool(a == b);
                    case BinOp::Ne: return C::Bool(a != b);
                    default: return C::Bool(!(std::isnan(a) || std::isnan(b)) && compare(op, a < b ? -1 : a > b ? 1 : 0));
                }
            }
            if (l.k == CVK::Int && r.k == CVK::Int) {
                int64_t a = l.i, b = r.i, res;
                switch (op) {
                    case BinOp::WrapAdd: return C::Int((int64_t)((uint64_t)a + (uint64_t)b));
                    case BinOp::WrapSub: return C::Int((int64_t)((uint64_t)a - (uint64_t)b));
                    case BinOp::WrapMul: return C::Int((int64_t)((uint64_t)a * (uint64_t)b));
                    case BinOp::Add: if (__builtin_add_overflow(a, b, &res)) throw StrHiba{"túlcsordulás"}; return C::Int(res);
                    case BinOp::Sub: if (__builtin_sub_overflow(a, b, &res)) throw StrHiba{"túlcsordulás"}; return C::Int(res);
                    case BinOp::Mul: if (__builtin_mul_overflow(a, b, &res)) throw StrHiba{"túlcsordulás"}; return C::Int(res);
                    case BinOp::Div: case BinOp::Mod:
                        if (b == 0) throw StrHiba{"osztás nullával"};
                        if (a == std::numeric_limits<int64_t>::min() && b == -1) throw StrHiba{"túlcsordulás"};
                        return C::Int(op == BinOp::Div ? a / b : a % b);
                    case BinOp::Eq: return C::Bool(a == b);
                    case BinOp::Ne: return C::Bool(a != b);
                    default: return C::Bool(compare(op, a < b ? -1 : a > b ? 1 : 0));
                }
            }
            if (l.k == CVK::Float && r.k == CVK::Float) {
                double a = l.f, b = r.f;
                switch (op) {
                    case BinOp::Add: return C::Float(a + b);
                    case BinOp::Sub: return C::Float(a - b);
                    case BinOp::Mul: return C::Float(a * b);
                    case BinOp::Div: return C::Float(a / b);
                    case BinOp::Mod: return C::Float(std::fmod(a, b));
                    case BinOp::Eq: return C::Bool(a == b);
                    case BinOp::Ne: return C::Bool(a != b);
                    default: return C::Bool(!(std::isnan(a) || std::isnan(b)) && compare(op, a < b ? -1 : a > b ? 1 : 0));  // NaN: hamis
                }
            }
            if (op == BinOp::Add && l.k == CVK::Str && r.k == CVK::Str) return C::Str(l.s + r.s);
            if (l.k == CVK::Bool && r.k == CVK::Bool) {
                if (op == BinOp::And) return C::Bool(l.b && r.b);
                if (op == BinOp::Or) return C::Bool(l.b || r.b);
            }
            if (op == BinOp::Eq) return C::Bool(l == r);
            if (op == BinOp::Ne) return C::Bool(!(l == r));
            throw StrHiba{"nem számolható ki fordításkor"};
        }
        case XK::Atvalt: {
            ConstVal v = fold(*e.x);
            bool egesz_e = true; __int128 x = 0; double xf = 0;
            if (v.k == CVK::Int) x = v.i;
            else if (v.k == CVK::Fixed) x = v.fix.ertek(v.i);
            else if (v.k == CVK::Float || v.k == CVK::F32) { egesz_e = false; xf = v.f; }
            else throw StrHiba{"nem számolható ki fordításkor"};
            auto nem_fer = [&]() {
                string s = egesz_e ? i128_str(x) : rust_f64(xf);
                return StrHiba{"átváltás: " + s + " nem fér el a(z) " + e.ty.name() + " típusban"};
            };
            auto i64ok = [](__int128 q) { return q >= std::numeric_limits<int64_t>::min() && q <= std::numeric_limits<int64_t>::max(); };
            switch (e.ty.k) {
                case TyK::Fixed: {
                    FixInt f = e.ty.fix;
                    if (egesz_e) { if (f.fits(x)) return C::Fixed(f.tarolt(x), f); }
                    else if (std::isfinite(xf) && f.fits(sat_i128(std::trunc(xf)))) return C::Fixed(f.tarolt(sat_i128(std::trunc(xf))), f);
                    throw nem_fer();
                }
                case TyK::Int:
                    if (egesz_e) { if (i64ok(x)) return C::Int((int64_t)x); }
                    else if (std::isfinite(xf) && i64ok(sat_i128(std::trunc(xf)))) return C::Int((int64_t)std::trunc(xf));
                    throw nem_fer();
                case TyK::Float: return C::Float(egesz_e ? (double)x : xf);
                case TyK::F32: return C::F32((double)(float)(egesz_e ? (double)x : xf));
                default: throw nem_fer();
            }
        }
        case XK::Cast: {
            ConstVal v = fold(*e.x);
            if (v.k == CVK::Float && e.ty.k == TyK::Int) return C::Int(sat_i64(v.f));
            if (v.k == CVK::Int && e.ty.k == TyK::Float) return C::Float((double)v.i);
            if (v.k == CVK::Bool && e.ty.k == TyK::Int) return C::Int(v.b ? 1 : 0);
            if (e.ty.k == TyK::Str) throw StrHiba{"string(...) konstans kifejezésben még nem támogatott"};
            throw StrHiba{"nem számolható ki fordításkor"};
        }
        default: throw StrHiba{"nem számolható ki fordításkor"};
    }
}

// Igaz, ha a blokk minden végrehajtási útja `return`-nel ér véget (vagy kilépés nélküli végtelen ciklussal).
bool always_returns(const vector<Stmt>& stmts) {
    for (auto& s : stmts) {
        switch (s.kind) {
            case SK::Return: return true;
            case SK::If:
                if (s.else_body) {
                    bool mind = true;
                    for (auto& b : s.branches) if (!always_returns(b.body)) { mind = false; break; }
                    if (mind && always_returns(*s.else_body)) return true;
                }
                break;
            // végtelen ciklus, amiből nincs break
            case SK::While:
                if (s.target->kind == EK::Bool && s.target->b && !contains_break(s.body)) return true;
                break;
            // a nem teljes match fordítási hiba, így ha minden ág visszatér, a match is
            case SK::Match: {
                if (s.arms.empty()) break;
                bool mind = true;
                for (auto& a : s.arms) if (!always_returns(a.body)) { mind = false; break; }
                if (mind) return true;
                break;
            }
            default: break;
        }
    }
    return false;
}

// `return` a `!` (érték nélküli, hibát adható) függvény sikeres végével.
TStmt ok_return(Ty ty) {
    TStmt s; s.kind = TSK::Return; s.has_e = true;
    s.e = Box<TExpr>(TExpr(XK::MakeOk, std::move(ty)));
    return s;
}

// A blokk végrehajtása nem folytatódik utána (return / break / continue).
bool diverges(const vector<Stmt>& stmts) {
    return always_returns(stmts) || (!stmts.empty() && (stmts.back().kind == SK::Break || stmts.back().kind == SK::Continue));
}

// Van-e a blokkban (a beágyazott ciklusok nélkül) ebből a ciklusból kilépő break.
bool contains_break(const vector<Stmt>& stmts) {
    for (auto& s : stmts) {
        switch (s.kind) {
            case SK::Break: return true;
            case SK::If:
                for (auto& b : s.branches) if (contains_break(b.body)) return true;
                if (s.else_body && contains_break(*s.else_body)) return true;
                break;
            case SK::Match:
                for (auto& a : s.arms) if (contains_break(a.body)) return true;
                break;
            default: break;
        }
    }
    return false;
}
