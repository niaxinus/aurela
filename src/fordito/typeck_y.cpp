// Típusellenőrző, 7. rész: gpu, bit, math, listaműveletek, rekordok.
#include "typeck_int.hpp"

namespace {
bool prim(const Ty& t) { return t.k == TyK::Int || t.k == TyK::Float || t.k == TyK::Bool || t.k == TyK::F32 || t.k == TyK::Fixed; }
}

// A `gpu` modul: adatpárhuzamos műveletek számlistákon (a lambdából GPU-kernel készül).
TExpr FnChecker::gpu(const string& name, const vector<Arg>& args, const string& full, Pos pos) {
    if (name == "elerheto" || name == "eszkoz") {
        if (!args.empty()) throw CompileError(pos, "a(z) '" + full + "' nem vár argumentumot");
        if (name == "elerheto") return rt_call("gpu_elerheto", {}, Ty::Bool());
        return rt_call("gpu_eszkoz", {}, Ty::Str());
    }
    if (name != "map" && name != "reduce" && name != "zip") throw CompileError(pos, "ismeretlen függvény: '" + full + "'");
    GpuOp op = name == "map" ? GpuOp::Map : name == "zip" ? GpuOp::Zip : GpuOp::Reduce;
    size_t want = op == GpuOp::Map ? 2 : 3;
    if (args.size() != want)
        throw CompileError(pos, "a(z) '" + full + "' " + std::to_string(want) + " argumentumot vár, de " + std::to_string(args.size()) + " kapott");
    // a bemenő lista eleme szám, bool, vagy (map / zip esetén) csupa ilyen mezőjű rekord
    auto elem_ok = [&](const Ty& t, const Expr& e) -> Ty {
        if (prim(t)) return t;
        if (t.k == TyK::Record) {
            if (op == GpuOp::Reduce)
                throw CompileError(e.pos, "a(z) '" + full + "' rekordlistán nem használható (a map és a zip igen)");
            const TRecord rec = program->records[t.id];
            for (auto& [mezo, mt] : rec.fields)
                if (!prim(mt))
                    throw CompileError(e.pos, "a(z) '" + full + "' rekordelemének minden mezője szám vagy bool legyen, de '" + rec.name + "." + mezo + "' típusa '" + mt.name() + "'");
            return t;
        }
        throw CompileError(e.pos, "a(z) '" + full + "' szám, bool vagy rekord elemű listát vár, nem '" + t.name() + "'");
    };
    TExpr list = value_expect(*args[0].value, nullptr);
    if (list.ty.k != TyK::List)
        throw CompileError(args[0].value->pos, "a(z) '" + full + "' szám, bool vagy rekord elemű listát vár, nem '" + list.ty.name() + "'");
    Ty elem = elem_ok(list.ty.a[0], *args[0].value);
    const Expr& fn_arg = *args[want - 1].value;
    Box<TExpr> init;
    Ty expected;
    if (op == GpuOp::Map) expected = Ty::Fn({elem}, Ty::Unknown());
    else if (op == GpuOp::Zip) {
        TExpr masik = value_expect(*args[1].value, nullptr);
        if (masik.ty.k != TyK::List)
            throw CompileError(args[1].value->pos, "a(z) '" + full + "' szám, bool vagy rekord elemű listát vár, nem '" + masik.ty.name() + "'");
        Ty elem2 = elem_ok(masik.ty.a[0], *args[1].value);
        init = Box<TExpr>(std::move(masik));
        expected = Ty::Fn({elem, elem2}, Ty::Unknown());
    } else {
        TExpr i = value_expect(*args[1].value, &elem);
        expect(i, elem, args[1].value->pos);
        init = Box<TExpr>(std::move(i));
        expected = Ty::Fn({elem, elem}, elem);
    }
    TExpr f = value_expect(fn_arg, &expected);
    Ty result;
    if (f.ty.k == TyK::Fn && op == GpuOp::Map && f.ty.a.size() == 1 && f.ty.a[0] == elem && prim(f.ty.ret())) result = Ty::List(f.ty.ret());
    else if (f.ty.k == TyK::Fn && op == GpuOp::Zip && f.ty.a.size() == 2 && f.ty.a[0] == elem && prim(f.ty.ret())) result = Ty::List(f.ty.ret());
    else if (op == GpuOp::Reduce && f.ty == expected) result = elem;
    else {
        string need;
        if (op == GpuOp::Map) need = "fn(" + elem.name() + ") -> szám vagy bool";
        else if (op == GpuOp::Zip) {
            string n = expected.name();
            const string suf = " -> ?";
            if (n.size() >= suf.size() && n.compare(n.size() - suf.size(), suf.size(), suf) == 0) n.erase(n.size() - suf.size());
            need = n + " -> szám vagy bool";
        } else need = expected.name();
        throw CompileError(fn_arg.pos, "a(z) '" + full + "' ilyen függvényt vár: " + need + ", de ez '" + f.ty.name() + "'");
    }
    if (f.kind != XK::Closure && f.kind != XK::FnRef)
        throw CompileError(fn_arg.pos, "a GPU-n futó függvény lambda vagy nevesített függvény lehet (nem változóban tárolt érték)");
    TExpr r(XK::Gpu, Ty::Task(result));
    r.gpuop = op; r.x = Box<TExpr>(std::move(list)); r.y = Box<TExpr>(std::move(f)); r.z = std::move(init);
    r.site = {module, fn_arg.pos};
    return r;
}

// A `bit` modul: bitműveletek 64 bites egészeken.
TExpr FnChecker::bit(const string& name, const vector<Arg>& args, const string& full, Pos pos) {
    vector<Ty> params; Ty ret; optional<BitOp> kind;
    if (name == "szoveg") { params = {Ty::Int(), Ty::Int()}; ret = Ty::Str(); }
    else if (name == "ertek") { params = {Ty::Str()}; ret = Ty::hibas(Ty::Int()); }
    else {
        auto l = bitop_lookup(name);
        if (!l) throw CompileError(pos, "ismeretlen függvény: '" + full + "'");
        ret = l->first == BitOp::Van ? Ty::Bool() : Ty::Int();
        params = vector<Ty>(l->second, Ty::Int());
        kind = l->first;
    }
    if (args.size() != params.size())
        throw CompileError(pos, "a(z) '" + full + "' " + std::to_string(params.size()) + " argumentumot vár, de " + std::to_string(args.size()) + " kapott");
    vector<TExpr> vals;
    for (size_t i = 0; i < args.size(); i++) {
        TExpr v = value_expect(*args[i].value, &params[i]);
        expect(v, params[i], args[i].value->pos);
        vals.push_back(std::move(v));
    }
    if (kind) { TExpr r(XK::Bit, ret); r.bitop = *kind; r.args = std::move(vals); return r; }
    return rt_call(name == "szoveg" ? "bit_szoveg" : "bit_ertek", std::move(vals), ret);
}

// A `math` modul függvényei (az abs / min / max int-re és float-ra is működik).
TExpr FnChecker::math(const string& name, const vector<Arg>& args, const string& full, Pos pos) {
    vector<TExpr> vals;
    for (auto& a : args) vals.push_back(value_expect(*a.value, nullptr));
    auto is = [&](size_t i, TyK k) { return vals[i].ty.k == k; };
    size_t n = vals.size();
    const char* func = nullptr; Ty ret;
    auto f1 = [&](const char* nm, const char* fn) { if (name == nm && n == 1 && is(0, TyK::Float)) { func = fn; ret = Ty::Float(); } };
    f1("gyok", "math_gyok"); f1("sin", "math_sin"); f1("cos", "math_cos"); f1("tan", "math_tan"); f1("ln", "math_ln");
    f1("exp", "math_exp"); f1("lefele", "math_lefele"); f1("felfele", "math_felfele"); f1("kerekit", "math_kerekit");
    auto two = [&](TyK k) { return n == 2 && is(0, k) && is(1, k); };
    if (name == "hatvany" && two(TyK::Float)) { func = "math_hatvany"; ret = Ty::Float(); }
    else if (name == "abs" && n == 1 && is(0, TyK::Int)) { func = "math_abs_int"; ret = Ty::Int(); }
    else if (name == "abs" && n == 1 && is(0, TyK::Float)) { func = "math_abs_float"; ret = Ty::Float(); }
    else if (name == "min" && two(TyK::Int)) { func = "math_min_int"; ret = Ty::Int(); }
    else if (name == "max" && two(TyK::Int)) { func = "math_max_int"; ret = Ty::Int(); }
    else if (name == "min" && two(TyK::Float)) { func = "math_min_float"; ret = Ty::Float(); }
    else if (name == "max" && two(TyK::Float)) { func = "math_max_float"; ret = Ty::Float(); }
    else if (name == "veletlen" && n == 0) { func = "math_veletlen"; ret = Ty::Float(); }
    else if (name == "veletlen_egesz" && two(TyK::Int)) { func = "math_veletlen_egesz"; ret = Ty::Int(); }
    if (!func) {
        string got;
        for (size_t i = 0; i < n; i++) { if (i) got += ", "; got += vals[i].ty.name(); }
        string sig;
        if (name == "hatvany") sig = "(float, float)";
        else if (name == "abs") sig = "(int) vagy (float)";
        else if (name == "min" || name == "max") sig = "(int, int) vagy (float, float)";
        else if (name == "veletlen") sig = "()";
        else if (name == "veletlen_egesz") sig = "(int, int)";
        else if (name == "PI" || name == "E") throw CompileError(pos, "a(z) '" + full + "' konstans, nem függvény");
        else sig = "(float)";
        throw CompileError(pos, "a(z) '" + full + "' paraméterei: " + sig + ", de ezt kapta: (" + got + ")");
    }
    return rt_call(func, std::move(vals), ret);
}

// `xs.each(f)`, `xs.map(f)`, `xs.filter(f)`, `xs.reduce(kezdo, f)`
TExpr FnChecker::list_op(ListOp op, TExpr list, const Ty& elem, const vector<Arg>& args, const string& full, Pos pos) {
    size_t want = (op == ListOp::Reduce || op == ListOp::ParReduce) ? 2 : 1;
    if (args.size() != want)
        throw CompileError(pos, "a(z) '" + full + "' " + std::to_string(want) + " argumentumot vár, de " + std::to_string(args.size()) + " kapott");
    const Expr& fn_arg = *args[want - 1].value;
    auto shape_error = [&](const Ty& got, const string& need) {
        return CompileError(fn_arg.pos, "a(z) '" + full + "' ilyen függvényt vár: " + need + ", de ez '" + got.name() + "'");
    };
    Box<TExpr> init;
    Ty expected, result_ty;
    switch (op) {
        case ListOp::Each: expected = Ty::Fn({elem}, Ty::Void()); result_ty = Ty::Void(); break;
        case ListOp::Map: case ListOp::ParMap: expected = Ty::Fn({elem}, Ty::Unknown()); result_ty = Ty::Unknown(); break;
        case ListOp::Filter: case ListOp::ParFilter: expected = Ty::Fn({elem}, Ty::Bool()); result_ty = list.ty; break;
        case ListOp::Reduce: {
            TExpr i = value_expect(*args[0].value, nullptr);
            Ty acc = i.ty;
            init = Box<TExpr>(std::move(i));
            expected = Ty::Fn({acc, elem}, acc); result_ty = acc;
            break;
        }
        // a párhuzamos összesítés részeredményei is elemek: az akkumulátor az elem típusa
        case ListOp::ParReduce: {
            TExpr i = value_expect(*args[0].value, &elem);
            expect(i, elem, args[0].value->pos);
            init = Box<TExpr>(std::move(i));
            expected = Ty::Fn({elem, elem}, elem); result_ty = elem;
            break;
        }
    }
    TExpr f = value_expect(fn_arg, &expected);
    if (f.ty.k != TyK::Fn) throw shape_error(f.ty, expected.name());
    const vector<Ty>& params = f.ty.a;
    const Ty& r = f.ty.ret();
    bool p1 = params.size() == 1 && params[0] == elem;
    if (op == ListOp::Each && p1) {}  // az each bármilyen visszatérési értékű függvényt elfogad
    else if ((op == ListOp::Map || op == ListOp::ParMap) && p1 && r.k != TyK::Void) result_ty = Ty::List(r);
    else if ((op == ListOp::Filter || op == ListOp::Reduce || op == ListOp::ParFilter || op == ListOp::ParReduce) && f.ty == expected) {}
    else if (op == ListOp::Map || op == ListOp::ParMap) throw shape_error(f.ty, "fn(" + elem.name() + ") -> T");
    else throw shape_error(f.ty, expected.name());
    // a párhuzamosan futó függvény törzsét a képesség-ellenőrző vizsgálja: ehhez a szimbóluma kell
    if (listop_parhuzamos(op) && f.kind != XK::Closure && f.kind != XK::FnRef)
        throw CompileError(fn_arg.pos, "a(z) '" + full + "' függvénye lambda vagy nevesített függvény lehet (nem változóban tárolt érték)");
    TExpr res(XK::ListOp, result_ty);
    res.listop = op; res.x = Box<TExpr>(std::move(list)); res.y = Box<TExpr>(std::move(f)); res.z = std::move(init);
    res.site = {module, fn_arg.pos};
    return res;
}

// `Pont(x: 1.0, y: 2.0)` – minden mezőt pontosan egyszer, név szerint kell megadni.
TExpr FnChecker::record_ctor(RecordId id, const string& full, const vector<Arg>& args, Pos pos) {
    const auto fields = program->records[id].fields;
    vector<std::tuple<string, Pos, TExpr, Pos>> ertekek;
    for (auto& a : args) {
        if (!a.name) {
            string names;
            for (size_t i = 0; i < fields.size(); i++) { if (i) names += ", "; names += fields[i].first + ": ..."; }
            throw CompileError(a.value->pos, "a rekord mezőit név szerint add meg: " + full + "(" + names + ")");
        }
        const string& name = a.name->first;
        size_t idx = fields.size();
        for (size_t i = 0; i < fields.size(); i++) if (fields[i].first == name) { idx = i; break; }
        if (idx == fields.size()) throw CompileError(a.name->second, "a(z) '" + full + "' rekordnak nincs '" + name + "' mezője");
        TExpr v = value_expect(*a.value, &fields[idx].second);
        ertekek.emplace_back(name, a.name->second, std::move(v), a.value->pos);
    }
    return record_ctor_kesz(id, full, std::move(ertekek), pos);
}

// Rekord a már kiértékelt mezőértékekből (név, a név helye, érték, az érték helye).
TExpr FnChecker::record_ctor_kesz(RecordId id, const string& full, vector<std::tuple<string, Pos, TExpr, Pos>> ertekek, Pos pos) {
    const auto fields = program->records[id].fields;
    vector<optional<TExpr>> values(fields.size());
    for (auto& [name, npos, v, vpos] : ertekek) {
        size_t idx = fields.size();
        for (size_t i = 0; i < fields.size(); i++) if (fields[i].first == name) { idx = i; break; }
        if (idx == fields.size()) throw CompileError(npos, "a(z) '" + full + "' rekordnak nincs '" + name + "' mezője");
        if (values[idx]) throw CompileError(npos, "a(z) '" + name + "' mező kétszer szerepel");
        expect(v, fields[idx].second, vpos);
        values[idx] = std::move(v);
    }
    string missing;
    bool van = false;
    for (size_t i = 0; i < fields.size(); i++) if (!values[i]) { if (van) missing += ", "; missing += fields[i].first; van = true; }
    if (van) throw CompileError(pos, "hiányzó mező(k): " + missing);
    TExpr r(XK::Record, Ty::Record(id, program->records[id].name));
    r.id = id;
    for (auto& v : values) r.args.push_back(std::move(*v));
    return r;
}
