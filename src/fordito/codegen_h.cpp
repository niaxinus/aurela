// Kódgenerátor, 4. rész: szabad segédfüggvények (típusok, elemzések, szövegkódolás).
#include <algorithm>
#include <cstring>
#include "codegen_int.hpp"

const char* const TBAA_LISTA_FEJ = "!9000";
static const char* const TBAA_DOUBLE = "!9001";
const char* const TBAA_METAADAT = "!8999 = !{!\"aurela tbaa\"}\n!9002 = !{!\"lista-fej\", !8999, i64 0}\n!9000 = !{!9002, !9002, i64 0}\n!9003 = !{!\"double\", !8999, i64 0}\n!9001 = !{!9003, !9003, i64 0}\n";

string tbaa(const Ty& ty) {
    if (llvm_type(ty) == "double") return cat(", !tbaa ", TBAA_DOUBLE);
    return "";
}

// Elemtípus kódja a futtatókörnyezet számára.
int64_t kind(const Ty& t) { return t.fajta(); }

// T! érték típusleírója a T fajtája szerint (a futtatókörnyezetben definiált).
string result_type_desc(const Ty& inner) {
    switch (inner.k) {
        case TyK::Fixed:
            if (!inner.fix.is_signed && inner.fix.bits == 64) return "@aur_result_u64_type";
            return "@aur_result_int_type";
        case TyK::Void: case TyK::Int: case TyK::Mutato: return "@aur_result_int_type";
        case TyK::Float: return "@aur_result_float_type";
        case TyK::F32: return "@aur_result_f32_type";
        case TyK::Bool: return "@aur_result_bool_type";
        default: return "@aur_result_obj_type";
    }
}

string list_type_desc(const TProgram& p, const Ty& elem) {
    switch (elem.k) {
        case TyK::Fixed:
            if (!elem.fix.is_signed && elem.fix.bits == 64) return "@aur_list_u64_type";
            return "@aur_list_int_type";
        case TyK::Int: case TyK::Mutato: return "@aur_list_int_type";
        case TyK::Float: return "@aur_list_float_type";
        case TyK::F32: return "@aur_list_f32_type";
        case TyK::Bool: return "@aur_list_bool_type";
        case TyK::Record:
            if (lapos_rekord(p, elem.id)) return inline_lista_tipus(p.records[elem.id].symbol);
            return "@aur_list_obj_type";
        default: return "@aur_list_obj_type";
    }
}

// A hely lépései előtti típusok: `[gyökér, 1. lépés után, …]`.
vector<Ty> hely_tipusok(const TProgram& p, const TPlace& place) {
    vector<Ty> ki{place.root_ty};
    for (auto& a : place.path) {
        const Ty akt = ki.back();
        Ty kov = Ty::Unknown();
        if (a.k == AccK::Field && akt.k == TyK::Record) kov = p.records[akt.id].fields[a.idx].second;
        else if (a.k == AccK::Index && akt.k == TyK::List) kov = akt.a[0];
        else if (a.k == AccK::MapKey && akt.k == TyK::Map) kov = akt.a[1];
        ki.push_back(kov);
    }
    return ki;
}

// A hely utolsó lépése egy lapos rekord lista eleme-e (`ps[i] = …`).
bool inline_elem_hely(const TProgram& p, const TPlace& place) {
    auto t = hely_tipusok(p, place);
    return !place.path.empty() && place.path.back().k == AccK::Index && inline_lista(p, t[t.size() - 2]);
}

// Lapos rekord (3.6): minden mezője szám vagy bool, nem felsorolt változat és nem packed.
bool lapos_rekord(const TProgram& p, RecordId id) {
    auto& r = p.records[id];
    if (r.valtozat || r.packed || r.fields.empty()) return false;
    for (auto& [n, t] : r.fields)
        if (!(t.k == TyK::Int || t.k == TyK::Float || t.k == TyK::Bool || t.k == TyK::F32 || t.k == TyK::Fixed)) return false;
    return true;
}

bool lapos_elem(const TProgram& p, const Ty& t) { return t.k == TyK::Record && lapos_rekord(p, t.id); }

bool inline_lista(const TProgram& p, const Ty& lista) { return lista.k == TyK::List && lapos_elem(p, lista.a[0]); }

string helyben_nev(const string& func, size_t k) { return cat("@\"aur.", escape_name(func), ".helyben", k, "\""); }

string inline_lista_tipus(const string& record_symbol) { return cat("@\"aur.listatype.", escape_name(record_symbol), "\""); }

string type_desc(const string& record_symbol) { return cat("@\"aur.type.", escape_name(record_symbol), "\""); }

string int_predicate(BinOp op) {
    switch (op) {
        case BinOp::Eq: return "eq";
        case BinOp::Ne: return "ne";
        case BinOp::Lt: return "slt";
        case BinOp::Le: return "sle";
        case BinOp::Gt: return "sgt";
        case BinOp::Ge: return "sge";
        default: fprintf(stderr, "nem összehasonlítás\n"); abort();
    }
}

string llvm_type(const Ty& t) {
    switch (t.k) {
        case TyK::Int: case TyK::Fixed: return "i64";
        case TyK::Float: case TyK::F32: return "double";
        case TyK::Bool: return "i1";
        case TyK::Void: return "void";
        case TyK::Str: case TyK::Atom: case TyK::List: case TyK::Record: case TyK::Fn: case TyK::Task: case TyK::Fallible:
        case TyK::Map: case TyK::Bajtok: case TyK::Mutato: case TyK::Enum: case TyK::Tuple: case TyK::Csatorna:
            return "ptr";
        case TyK::Unknown: fprintf(stderr, "kikövetkeztetetlen típus a kódgenerálásban\n"); abort();
        case TyK::BpfKorny: case TyK::BpfUt: fprintf(stderr, "BPF-környezet natív kódban\n"); abort();
        // a gyűrűpuffer modulváltozója natívan csak egy helyőrző (a map a futtatókörnyezetben él)
        case TyK::BpfGyuru: return "i64";
    }
    abort();
}

// A double literált bitpontosan, hexadecimális formában írjuk ki.
string float_literal(double v) {
    uint64_t b;
    memcpy(&b, &v, 8);
    char buf[32];
    snprintf(buf, sizeof buf, "0x%016llX", (unsigned long long)b);
    return buf;
}

// Teljes Aurela név (pl. `matek.gyok`) → LLVM szimbólum.
string symbol(const string& name) { return cat("@\"aur.", escape_name(name), "\""); }

// Bájtok C-szöveg literálba (`c"..."`) kódolva.
string encode_bytes(const string& s) {
    string enc;
    for (unsigned char b : s) {
        if (b >= 0x20 && b < 0x7f && b != '"' && b != '\\') enc += (char)b;
        else { char buf[8]; snprintf(buf, sizeof buf, "\\%02X", b); enc += buf; }
    }
    return enc;
}

// Idézőjeles LLVM-névben a `"`, a `\` és a vezérlőkarakterek nem állhatnak nyersen.
string escape_name(const string& name) {
    string out;
    char buf[8];
    for (size_t i = 0; i < name.size(); i++) {
        unsigned char c = name[i];
        bool vezerlo = c < 0x20 || c == 0x7f;
        // U+0080..U+009F (UTF-8: C2 80..C2 9F)
        if (c == 0xC2 && i + 1 < name.size() && (unsigned char)name[i + 1] >= 0x80 && (unsigned char)name[i + 1] <= 0x9F) {
            snprintf(buf, sizeof buf, "\\%02X", c); out += buf;
            snprintf(buf, sizeof buf, "\\%02X", (unsigned char)name[i + 1]); out += buf;
            i++;
            continue;
        }
        if (c == '"' || c == '\\' || vezerlo) { snprintf(buf, sizeof buf, "\\%02X", c); out += buf; }
        else out += (char)c;
    }
    return out;
}

// ---- injektív gyorsítótár-kulcs a konstansokhoz (a Rust `{:?}` helyett) ----
static void ty_key(const Ty& t, string& o) {
    o += cat("(", (int)t.k, ",", t.id, ",", t.name_.size(), ":", t.name_, ",", t.fix.bits, t.fix.is_signed ? "s" : "u", (int)t.korny);
    for (auto& x : t.a) { o += ","; ty_key(x, o); }
    if (t.r) { o += ";"; ty_key(*t.r, o); }
    o += ")";
}
static void cv_key_in(const ConstVal& c, string& o) {
    uint64_t fb;
    memcpy(&fb, &c.f, 8);
    o += cat("{", (int)c.k, ",", c.i, ",", fb, ",", (int)c.b, ",", c.fix.bits, c.fix.is_signed ? "s" : "u", ",", c.s.size(), ":", c.s, ",");
    ty_key(c.t1, o); o += ","; ty_key(c.t2, o);
    for (auto& e : c.elems) { o += ","; cv_key_in(e, o); }
    o += "}";
}
string cv_key(const ConstVal& c) { string o; cv_key_in(c, o); return o; }

// ---- async feladattörzs ----
string task_body(const TFunction& f) {
    string body;
    vector<string> args;
    for (size_t i = 0; i < f.params.size(); i++) {
        const Ty& ty = f.locals[f.params[i]].ty;
        body += cat("  %s", i, " = call ptr @aur_task_arg(ptr %task, i64 ", i, ")\n");
        body += cat("  %b", i, " = load i64, ptr %s", i, "\n");
        optional<string> conv;
        switch (ty.k) {
            case TyK::Int: case TyK::Fixed: break;
            case TyK::Float: case TyK::F32: conv = cat("bitcast i64 %b", i, " to double"); break;
            case TyK::Bool: conv = cat("trunc i64 %b", i, " to i1"); break;
            default: conv = cat("inttoptr i64 %b", i, " to ptr");
        }
        string v;
        if (conv) { body += cat("  %a", i, " = ", *conv, "\n"); v = cat("%a", i); }
        else v = cat("%b", i);
        args.push_back(llvm_type(ty) + " " + v);
    }
    string a;
    for (size_t i = 0; i < args.size(); i++) { if (i) a += ", "; a += args[i]; }
    string call = cat("call ", llvm_type(f.ret), " ", symbol(f.symbol), "(", a, ")");
    string result;
    switch (f.ret.k) {
        case TyK::Void: body += cat("  ", call, "\n"); result = "0"; break;
        case TyK::Int: case TyK::Fixed: body += cat("  %r = ", call, "\n"); result = "%r"; break;
        default: {
            body += cat("  %r = ", call, "\n");
            const char* conv = (f.ret.k == TyK::Float || f.ret.k == TyK::F32) ? "bitcast double %r to i64"
                             : f.ret.k == TyK::Bool ? "zext i1 %r to i64" : "ptrtoint ptr %r to i64";
            body += cat("  %rb = ", conv, "\n");
            result = "%rb";
        }
    }
    return cat("define internal i64 @\"aur.taskbody.", escape_name(f.symbol), "\"(ptr %task) {\nentry:\n", body, "  ret i64 ", result, "\n}\n");
}

// ---- COW-egyediség előrehozása és mozgatás-elemzések ----
namespace {
struct Gyujto {
    std::set<size_t> irt, kizart;
    std::map<size_t, size_t> osszes, kolcson;
    vector<vector<TStmt>> blokkok;
    vector<optional<size_t>> visszaadott;
};

void hely(Gyujto& g, const TPlace& p) {
    if (!p.root.global) {
        if (p.path.empty()) g.kizart.insert(p.root.id);
        else g.irt.insert(p.root.id);
    }
}

void kif(Gyujto& g, const TExpr& e) {
    switch (e.kind) {
        case XK::Local: g.osszes[e.id]++; break;
        case XK::Field: case XK::Index: case XK::Len:
            if (e.x->kind == XK::Local) g.kolcson[e.x->id]++;
            break;
        // a lista helyben módosítása: írás (a hely gyökere egészében nem cserélődik)
        case XK::Push: case XK::Pop: case XK::ListMut:
            if (!e.place->root.global) g.irt.insert(e.place->root.id);
            break;
        // a hibakezelő a hibát helyi változóba írja (egészében), a blokkja utasításait külön nézzük
        case XK::Else:
            if (e.err_local) g.kizart.insert(*e.err_local);
            if (e.handler.block) g.blokkok.push_back(e.handler.stmts);
            break;
        default: break;
    }
}

void utasitasok(Gyujto& g, const vector<TStmt>& stmts) {
    for (auto& s : stmts) {
        switch (s.kind) {
            case TSK::Store: hely(g, *s.place); break;
            // `return x`: mozgatás, nem megosztás
            case TSK::Return:
                if (s.has_e) {
                    if (s.e->kind == XK::Local) { g.kolcson[s.e->id]++; g.visszaadott.push_back(s.e->id); }
                    else g.visszaadott.push_back(std::nullopt);
                } else g.visszaadott.push_back(std::nullopt);
                break;
            case TSK::If:
                for (auto& [c, b] : s.branches) utasitasok(g, b);
                utasitasok(g, s.else_body);
                break;
            case TSK::While: utasitasok(g, s.body); break;
            case TSK::Atiranyit: { vector<TStmt> egy{*s.inner}; utasitasok(g, egy); break; }
            default: break;
        }
    }
}
}  // namespace

Gyujt gyujt(const vector<TStmt>& stmts, const TExpr* felt) {
    Gyujto g;
    auto cb = [&](const TExpr& e) { kif(g, e); };
    for (auto& s : stmts) visit_stmt(s, cb);
    if (felt) visit_expr(*felt, cb);
    utasitasok(g, stmts);
    while (!g.blokkok.empty()) {
        auto b = std::move(g.blokkok.back());
        g.blokkok.pop_back();
        utasitasok(g, b);
    }
    // a hívó (egyedi_jeloltek) az `irt`-et is kéri: a Gyujt struktúrába belefér
    Gyujt r;
    r.visszaadott = std::move(g.visszaadott);
    r.kizart = std::move(g.kizart);
    r.osszes = std::move(g.osszes);
    r.kolcson = std::move(g.kolcson);
    r.irt = std::move(g.irt);
    return r;
}

vector<size_t> egyedi_jeloltek(const vector<TStmt>& stmts, const TExpr* felt) {
    Gyujt g = gyujt(stmts, felt);
    vector<size_t> ki;
    for (size_t id : g.irt) {
        if (g.kizart.count(id)) continue;
        size_t o = g.osszes.count(id) ? g.osszes[id] : 0;
        size_t k = g.kolcson.count(id) ? g.kolcson[id] : 0;
        if (o <= k) ki.push_back(id);
    }
    std::sort(ki.begin(), ki.end());
    return ki;
}

// Egyszerű (Int / Local) kifejezések egyenlősége az `athelyezheto`-hez.
static bool egyszeru_egyenlo(const TExpr& a, const TExpr& b) {
    if (a.kind != b.kind || a.ty != b.ty) return false;
    if (a.kind == XK::Int) return a.i == b.i;
    if (a.kind == XK::Local) return a.id == b.id;
    return false;
}

// Áthelyezhető-e a tárolás (`x = f(x)`, `xs[i] = f(xs[i])`): a hívás melyik argumentuma viszi el a hely értékét.
optional<size_t> athelyezheto(const TPlace& place, const TExpr& value) {
    if (value.kind != XK::Call) return std::nullopt;
    if (place.root.global) return std::nullopt;
    size_t gyoker = place.root.id;
    if (!value.ty.is_ref()) return std::nullopt;
    auto egyezik = [&](const TExpr& a) -> bool {
        if (place.path.empty()) return a.kind == XK::Local && a.id == gyoker;
        if (place.path.size() == 1 && place.path[0].k == AccK::Index) {
            const TExpr& ix = *place.path[0].e;
            return a.kind == XK::Index && a.x->kind == XK::Local && a.x->id == gyoker
                && (ix.kind == XK::Int || ix.kind == XK::Local)
                && !(ix.kind == XK::Local && ix.id == gyoker)
                && egyszeru_egyenlo(*a.y, ix);
        }
        return false;
    };
    optional<size_t> k;
    for (size_t i = 0; i < value.args.size(); i++) if (egyezik(value.args[i])) { k = i; break; }
    if (!k) return std::nullopt;
    // a gyökérváltozó összes előfordulása az argumentumokban: pontosan egy (a kivett)
    int db = 0;
    for (auto& a : value.args)
        visit_expr(a, [&](const TExpr& e) { if (e.kind == XK::Local && e.id == gyoker) db++; });
    if (db == 1) return k;
    return std::nullopt;
}

// A modulváltozók zárjának sorszáma: a modulok a modulváltozóik első előfordulásának sorrendjében.
vector<int64_t> zar_sorszamok(const TProgram& p) {
    vector<string> modulok;
    vector<int64_t> ki;
    for (auto& g : p.globals) {
        auto pos = g.symbol.rfind('.');
        string m = pos == string::npos ? "" : g.symbol.substr(0, pos);
        auto it = std::find(modulok.begin(), modulok.end(), m);
        if (it != modulok.end()) ki.push_back(it - modulok.begin());
        else { modulok.push_back(m); ki.push_back((int64_t)modulok.size() - 1); }
    }
    return ki;
}

// A függvénytörzs által olvasott vagy írt modulváltozók.
void hasznalt_globalisok(const TStmt& s, std::set<size_t>& ki) {
    auto helyg = [&](const TPlace& p) { if (p.root.global) ki.insert(p.root.id); };
    if (s.kind == TSK::Store) helyg(*s.place);
    vector<size_t> talalt;
    visit_stmt(s, [&](const TExpr& e) {
        switch (e.kind) {
            case XK::Global: talalt.push_back(e.id); break;
            case XK::Push: case XK::Pop: case XK::ListMut:
                if (e.place->root.global) talalt.push_back(e.place->root.id);
                break;
            default: break;
        }
    });
    ki.insert(talalt.begin(), talalt.end());
    // a beágyazott utasítások Store-jai (if / while / else-blokk)
    switch (s.kind) {
        case TSK::If:
            for (auto& [c, b] : s.branches) for (auto& x : b) hasznalt_globalisok(x, ki);
            for (auto& x : s.else_body) hasznalt_globalisok(x, ki);
            break;
        case TSK::While: for (auto& x : s.body) hasznalt_globalisok(x, ki); break;
        case TSK::Atiranyit: hasznalt_globalisok(*s.inner, ki); break;
        default: break;
    }
    vector<vector<TStmt>> blokkok;
    visit_stmt(s, [&](const TExpr& e) {
        if (e.kind == XK::Else && e.handler.block) blokkok.push_back(e.handler.stmts);
    });
    for (auto& b : blokkok) for (auto& x : b) hasznalt_globalisok(x, ki);
}
