// BPF-cél: a `@bpf("…")` jelölésű függvényekből a kernelbe tölthető BPF-program készül (a Rust `bpf.rs` portja).
#include "bpf.hpp"
#include <algorithm>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <set>
#include <sstream>
#include <unordered_map>
#include "bitops.hpp"
#include "codegen_util.hpp"
#include "gpu.hpp"

using std::string;
using std::vector;
using std::optional;

namespace {

// A kernel segédfüggvényeinek sorszámai (`enum bpf_func_id`).
constexpr int64_t MAP_LOOKUP = 1, MAP_UPDATE = 2, MAP_DELETE = 3, KTIME_GET_NS = 5, GET_PRANDOM_U32 = 7,
                  GET_SMP_PROCESSOR_ID = 8, GET_CURRENT_PID_TGID = 14, GET_CURRENT_UID_GID = 15, RINGBUF_OUTPUT = 130;
constexpr int64_t UT_MERET = 256;  // a bpf_d_path puffere (bájt)

// Kernelstruktúra mezőjének eltolása: a betöltő tölti ki a futó kernel BTF-jéből.
string btf_mezo_symbol(const string& strukt, const string& mezo) { return cat("@\"aur.btf.", strukt, ".", mezo, "\""); }

const TFunction& find_fn(const TProgram& p, const string& symbol) {
    for (auto& f : p.functions) if (f.symbol == symbol) return f;
    fprintf(stderr, "ismeretlen függvény: %s\n", symbol.c_str());
    abort();
}

string fn_symbol(const string& symbol) { return "@\"b." + symbol + "\""; }
string map_symbol(size_t index) { return cat("@\"aur.map.", index, "\""); }

bool elojeles(const Ty& t) { return t.k == TyK::Int || (t.k == TyK::Fixed && t.fix.is_signed); }

string join(const vector<string>& v, const string& sep) {
    string r;
    for (size_t i = 0; i < v.size(); i++) { if (i) r += sep; r += v[i]; }
    return r;
}

// Szöveg LLVM-metaadat literálként (a nem nyomtatható bájtok, az idézőjel és a backslash kódolva).
string md_szoveg(const string& s) {
    string ki = "\"";
    for (unsigned char b : s) {
        if (b >= 0x20 && b < 0x7f && b != '"' && b != '\\') ki += (char)b;
        else { char buf[8]; snprintf(buf, sizeof buf, "\\%02X", b); ki += buf; }
    }
    ki += '"';
    return ki;
}

// ---- hibakeresési információ ----
struct Dbg {
    vector<string> sorok;  // a metaadat-csomópontok (`!N = …`)
    size_t cu = 0;
    std::map<string, size_t> fajlok;
    std::map<std::pair<size_t, size_t>, size_t> helyek;
    size_t long_t = 0, ptr_t = 0, ures_tipus = 0, belepo_tipus = 0;

    size_t csomopont(string s) { sorok.push_back(std::move(s)); return sorok.size() - 1; }

    explicit Dbg(const TProgram& p) {
        // a fordítási egység a belépő modul fájljával
        string elso = p.forrasok.empty() ? "" : p.forrasok.back().first;
        size_t cu_fajl = fajl(p, elso);
        cu = csomopont(cat("distinct !DICompileUnit(language: DW_LANG_C99, file: !", cu_fajl, ", producer: \"aurela\", isOptimized: true, runtimeVersion: 0, emissionKind: FullDebug)"));
        long_t = csomopont("!DIBasicType(name: \"long\", size: 64, encoding: DW_ATE_signed)");
        ptr_t = csomopont("!DIDerivedType(tag: DW_TAG_pointer_type, baseType: null, size: 64)");
        ures_tipus = csomopont("!DISubroutineType(types: !{null})");
        belepo_tipus = csomopont(cat("!DISubroutineType(types: !{!", long_t, ", !", ptr_t, "})"));
    }

    // a modul forrásfájlja (a szövegével együtt)
    size_t fajl(const TProgram& p, const string& modul) {
        auto it = fajlok.find(modul);
        if (it != fajlok.end()) return it->second;
        std::filesystem::path ut;
        for (auto& [n, f] : p.forrasok) if (n == modul) { ut = f; break; }
        std::error_code ec;
        std::filesystem::path abs = std::filesystem::canonical(ut, ec);
        if (ec) abs = ut;
        string nev = abs.filename().empty() ? "?.aur" : abs.filename().string();
        string konyvtar = abs.has_parent_path() ? abs.parent_path().string() : "";
        string forras;
        {
            std::ifstream f(abs, std::ios::binary);
            if (f) { std::ostringstream ss; ss << f.rdbuf(); forras = ss.str(); }
        }
        size_t i = csomopont(cat("!DIFile(filename: ", md_szoveg(nev), ", directory: ", md_szoveg(konyvtar), ", source: ", md_szoveg(forras), ")"));
        fajlok[modul] = i;
        return i;
    }

    size_t alprogram(const TProgram& p, const string& symbol, const string& nev, size_t sor, bool belepo) {
        // a szimbólum modulja: a leghosszabb illeszkedő modulnév-előtag
        string modul = "main";
        size_t legjobb = 0;
        bool van = false;
        for (auto& [n, f] : p.forrasok) {
            string elotag = n + ".";
            if (symbol.compare(0, elotag.size(), elotag) == 0 && (!van || n.size() >= legjobb)) { modul = n; legjobb = n.size(); van = true; }
        }
        size_t fj = fajl(p, modul);
        size_t tipus;
        const char* jelzok;
        if (belepo) { tipus = belepo_tipus; jelzok = "DISPFlagDefinition | DISPFlagOptimized"; }
        else { tipus = ures_tipus; jelzok = "DISPFlagLocalToUnit | DISPFlagDefinition | DISPFlagOptimized"; }
        // a belépési pont paraméterének neve (a kernel a BTF-ben névtelen paramétert nem fogad el)
        string megtartott;
        if (belepo) {
            size_t sp = sorok.size() + 1;
            size_t v = csomopont(cat("!DILocalVariable(name: \"ctx\", arg: 1, scope: !", sp, ", file: !", fj, ", line: ", sor, ", type: !", ptr_t, ")"));
            megtartott = cat(", retainedNodes: !{!", v, "}");
        }
        return csomopont(cat("distinct !DISubprogram(name: ", md_szoveg(nev), ", scope: !", fj, ", file: !", fj, ", line: ", sor, ", type: !", tipus,
                             ", scopeLine: ", sor, ", flags: DIFlagPrototyped, spFlags: ", jelzok, ", unit: !", cu, megtartott, ")"));
    }

    size_t hely(size_t sor, size_t scope) {
        auto it = helyek.find({sor, scope});
        if (it != helyek.end()) return it->second;
        size_t i = csomopont(cat("!DILocation(line: ", sor, ", column: 1, scope: !", scope, ")"));
        helyek[{sor, scope}] = i;
        return i;
    }

    void kiir(string& out) const {
        size_t n = sorok.size();
        out += cat("\n!llvm.dbg.cu = !{!", cu, "}\n");
        out += cat("!llvm.module.flags = !{!", n, ", !", n + 1, "}\n");
        for (size_t i = 0; i < sorok.size(); i++) out += cat("!", i, " = ", sorok[i], "\n");
        out += cat("!", n, " = !{i32 2, !\"Debug Info Version\", i32 3}\n");
        out += cat("!", n + 1, " = !{i32 7, !\"Dwarf Version\", i32 5}\n");
    }
};

// A függvény első forrássora (az első sorjelölő).
size_t elso_sor(const TFunction& f) {
    for (auto& s : f.body) if (s.kind == TSK::Sor) return s.line;
    return 1;
}

// Érték LLVM-típusa a BPF-kódban.
string ll(const TProgram& p, const Ty& t) {
    switch (t.k) {
        case TyK::Int: case TyK::Fixed: return "i64";
        case TyK::Bool: return "i1";
        case TyK::Void: return "void";
        case TyK::BpfKorny: return "ptr";
        case TyK::BpfUt: return "{ ptr, i64 }";
        case TyK::Record:
            if (p.records[t.id].packed) {
                size_t n = p.records[t.id].fields.size();
                return "{ " + join(vector<string>(n, "i64"), ", ") + " }";
            }
            [[fallthrough]];
        default: fprintf(stderr, "a képesség-ellenőrző kiszűri\n"); abort();
    }
}

// Nulla érték egy típushoz (a hibaágon visszaadott, nem használt eredmény).
const char* nulla(const Ty& t) {
    switch (t.k) {
        case TyK::Int: case TyK::Fixed: return "0";
        case TyK::Bool: return "false";
        case TyK::BpfKorny: return "null";
        default: return "zeroinitializer";
    }
}

struct FnEmit {
    const TProgram& p;
    const TFunction& f;
    Dbg& dbg;
    size_t scope = 0, sor = 0;
    string body, allocas;
    vector<string> slots;
    size_t tmp = 0, label = 0;
    string current = "entry";
    bool terminated = false;
    vector<std::pair<string, string>> loops;

    FnEmit(const TProgram& p_, const TFunction& f_, Dbg& d) : p(p_), f(f_), dbg(d) {
        sor = elso_sor(f);
        auto pos = f.symbol.rfind('.');
        string nev = pos == string::npos ? f.symbol : f.symbol.substr(pos + 1);
        scope = dbg.alprogram(p, f.symbol, nev, sor, false);
    }

    string emit() {
        for (size_t i = 0; i < f.locals.size(); i++) slots.push_back(cat("%v", i));
        string al;
        for (size_t i = 0; i < f.locals.size(); i++) al += cat("  %v", i, " = alloca ", ll(p, f.locals[i].ty), "\n");
        vector<string> params{"ptr %hiba"};
        for (auto id : f.params) {
            string t = ll(p, f.locals[id].ty);
            params.push_back(cat(t, " %a", id));
            al += cat("  store ", t, " %a", id, ", ptr %v", id, "\n");
        }
        for (auto& s : f.body) stmt(s);
        if (!terminated) {
            if (f.ret.k == TyK::Void) term("ret void");
            else term("unreachable");
        }
        return cat("define internal ", ll(p, f.ret), " ", fn_symbol(f.symbol), "(", join(params, ", "), ") #0 !dbg !", scope, " {\nentry:\n", al, allocas, body, "}\n");
    }

    string t() { tmp++; return "%t" + std::to_string(tmp); }
    string lab(const string& base) { label++; return base + "." + std::to_string(label); }
    void line(const string& s) {
        size_t h = dbg.hely(sor, scope);
        body += "  "; body += s; body += cat(", !dbg !", h, "\n");
    }
    string val(const string& instr) { string x = t(); line(x + " = " + instr); return x; }
    void term(const string& s) { line(s); terminated = true; }
    void block_start(const string& l) { body += l; body += ":\n"; current = l; terminated = false; }

    // Veremhely a belépő blokkban (a kulcsoknak, értékeknek, ideiglenes rekordoknak).
    string alloca_(const string& ty) {
        string x = t();
        allocas += cat("  ", x, " = alloca ", ty, "\n");
        return x;
    }

    // Futásidejű hiba, ha `cond` igaz: a hibajelző beállítása és visszatérés.
    void hiba_ha(const string& cond) {
        string rossz = lab("hiba"), jo = lab("ok");
        term(cat("br i1 ", cond, ", label %", rossz, ", label %", jo));
        block_start(rossz);
        line("store i8 1, ptr %hiba");
        if (f.ret.k == TyK::Void) term("ret void");
        else term(cat("ret ", ll(p, f.ret), " ", nulla(f.ret)));
        block_start(jo);
    }

    void block(const vector<TStmt>& ss) { for (auto& s : ss) stmt(s); }

    void stmt(const TStmt& s) {
        if (s.kind == TSK::Sor) { sor = s.line; return; }
        if (terminated) { string l = lab("dead"); block_start(l); }
        switch (s.kind) {
            case TSK::Sor: break;
            case TSK::Atiranyit: fprintf(stderr, "átirányítás a BPF-ben\n"); abort();
            case TSK::Store: {
                string x = expr(*s.e);
                string slot = slots[s.place->root.id];
                line(cat("store ", ll(p, s.e->ty), " ", x, ", ptr ", slot));
                break;
            }
            case TSK::Expr: expr(*s.e); break;
            case TSK::Return:
                if (!s.has_e) term("ret void");
                else { string x = expr(*s.e); term(cat("ret ", ll(p, s.e->ty), " ", x)); }
                break;
            case TSK::Break: term("br label %" + loops.back().second); break;
            case TSK::Continue: term("br label %" + loops.back().first); break;
            case TSK::While: {
                string c = lab("cond"), b = lab("body"), e = lab("end");
                term("br label %" + c);
                block_start(c);
                string x = expr(*s.e);
                term(cat("br i1 ", x, ", label %", b, ", label %", e));
                block_start(b);
                loops.emplace_back(c, e);
                block(s.body);
                loops.pop_back();
                if (!terminated) term("br label %" + c);
                block_start(e);
                break;
            }
            case TSK::If: {
                string end = lab("ifend");
                for (auto& [cond, bd] : s.branches) {
                    string then = lab("then"), next = lab("next");
                    string x = expr(cond);
                    term(cat("br i1 ", x, ", label %", then, ", label %", next));
                    block_start(then);
                    block(bd);
                    if (!terminated) term("br label %" + end);
                    block_start(next);
                }
                block(s.else_body);
                if (!terminated) term("br label %" + end);
                block_start(end);
                break;
            }
        }
    }

    string expr(const TExpr& e) {
        switch (e.kind) {
            case XK::Int: return std::to_string(e.i);
            case XK::Bool: return e.b ? "true" : "false";
            case XK::Local: return val(cat("load ", ll(p, e.ty), ", ptr ", slots[e.id]));
            case XK::Unary: {
                string v = expr(*e.x);
                if (e.unop == UnOp::Neg) return val(cat("sub i64 0, ", v));
                return val(cat("xor i1 ", v, ", true"));
            }
            case XK::Binary: {
                if (e.binop == BinOp::And || e.binop == BinOp::Or) {
                    string lv = expr(*e.x);
                    string from_l = current;
                    string rhs = lab("rhs"), end = lab("lend");
                    const char* shortv;
                    string br;
                    if (e.binop == BinOp::And) { shortv = "false"; br = cat("br i1 ", lv, ", label %", rhs, ", label %", end); }
                    else { shortv = "true"; br = cat("br i1 ", lv, ", label %", end, ", label %", rhs); }
                    term(br);
                    block_start(rhs);
                    string rv = expr(*e.y);
                    string from_r = current;
                    term("br label %" + end);
                    block_start(end);
                    return val(cat("phi i1 [ ", shortv, ", %", from_l, " ], [ ", rv, ", %", from_r, " ]"));
                }
                string a = expr(*e.x);
                string b = expr(*e.y);
                const Ty& lt = e.x->ty;
                if (lt.k == TyK::Int) return int_binary(e.binop, a, b);
                if (lt.k == TyK::Fixed) return fix_binary(e.binop, lt.fix, a, b);
                if (lt.k == TyK::Bool) {
                    const char* pred = e.binop == BinOp::Eq ? "eq" : "ne";
                    return val(cat("icmp ", pred, " i1 ", a, ", ", b));
                }
                fprintf(stderr, "BPF-ben nem támogatott operandus\n"); abort();
            }
            case XK::Cast: {
                string v = expr(*e.x);
                if (e.x->ty.k == TyK::Bool && e.ty.k == TyK::Int) return val(cat("zext i1 ", v, " to i64"));
                if (e.x->ty == e.ty) return v;
                fprintf(stderr, "BPF-ben nem támogatott átváltás\n"); abort();
            }
            case XK::Atvalt: {
                string v = expr(*e.x);
                return atvalt(v, e.x->ty, e.ty);
            }
            case XK::Call: {
                vector<string> list{"ptr %hiba"};
                for (auto& a : e.args) { string v = expr(a); list.push_back(ll(p, a.ty) + " " + v); }
                string t_ = ll(p, e.ty);
                string call = cat("call ", t_, " ", fn_symbol(e.s), "(", join(list, ", "), ")");
                string r;
                if (e.ty.k == TyK::Void) line(call);
                else r = val(call);
                // a hívott függvény hibája: továbbadjuk
                string h = val("load i8, ptr %hiba");
                string c = val(cat("icmp ne i8 ", h, ", 0"));
                hiba_ha(c);
                return r;
            }
            case XK::Field: {
                string v = expr(*e.x);
                string t_ = ll(p, e.x->ty);
                return val(cat("extractvalue ", t_, " ", v, ", ", e.id));
            }
            case XK::Record: {
                string t_ = ll(p, e.ty);
                string acc = "undef";
                for (size_t i = 0; i < e.args.size(); i++) {
                    string v = expr(e.args[i]);
                    acc = val(cat("insertvalue ", t_, " ", acc, ", i64 ", v, ", ", i));
                }
                return acc;
            }
            case XK::Bit: {
                vector<string> vals;
                for (auto& a : e.args) vals.push_back(expr(a));
                string out;
                size_t n = tmp;
                string result = bitop_emit(e.bitop, vals, [&]() { n++; return "%t" + std::to_string(n); }, out);
                tmp = n;
                body += out;
                return result;
            }
            case XK::RtCall: return rt_call(e.s, e.args, e.ty);
            case XK::Bpf: return bpf(e.bpfop, e.args, e.ty);
            case XK::Else: return else_expr(*e.x, e.handler, e.ty);
            default: fprintf(stderr, "a képesség-ellenőrző kiszűri\n"); abort();
        }
    }

    // int (64 bites, előjeles) művelet: összeadás és szorzás körbefordul; az osztás nullával és a MIN / -1 hiba.
    string int_binary(BinOp op, const string& a, const string& b) {
        const char* pred = nullptr;
        switch (op) {
            case BinOp::Eq: pred = "eq"; break; case BinOp::Ne: pred = "ne"; break;
            case BinOp::Lt: pred = "slt"; break; case BinOp::Le: pred = "sle"; break;
            case BinOp::Gt: pred = "sgt"; break; case BinOp::Ge: pred = "sge"; break;
            default: break;
        }
        if (pred) return val(cat("icmp ", pred, " i64 ", a, ", ", b));
        switch (op) {
            case BinOp::Add: case BinOp::WrapAdd: return val(cat("add i64 ", a, ", ", b));
            case BinOp::Sub: case BinOp::WrapSub: return val(cat("sub i64 ", a, ", ", b));
            case BinOp::Mul: case BinOp::WrapMul: return val(cat("mul i64 ", a, ", ", b));
            case BinOp::Div: case BinOp::Mod: {
                string nulla_ = val(cat("icmp eq i64 ", b, ", 0"));
                hiba_ha(nulla_);
                string m1 = val(cat("icmp eq i64 ", b, ", -1"));
                string mn = val(cat("icmp eq i64 ", a, ", ", INT64_MIN));
                string tul = val(cat("and i1 ", m1, ", ", mn));
                if (op == BinOp::Div) {
                    hiba_ha(tul);
                    return elojeles_osztas(a, b, true);
                }
                // MIN % -1 = 0
                string r = elojeles_osztas(a, b, false);
                return val(cat("select i1 ", tul, ", i64 0, i64 ", r));
            }
            default: abort();
        }
    }

    // Előjeles osztás / maradék előjel nélküli osztással (a BPF v3 utasításkészletében nincs előjeles osztás).
    string elojeles_osztas(const string& a, const string& b, bool hanyados) {
        string na = val(cat("icmp slt i64 ", a, ", 0"));
        string ma = val(cat("sub i64 0, ", a));
        string aa = val(cat("select i1 ", na, ", i64 ", ma, ", i64 ", a));
        string nb = val(cat("icmp slt i64 ", b, ", 0"));
        string mb = val(cat("sub i64 0, ", b));
        string bb = val(cat("select i1 ", nb, ", i64 ", mb, ", i64 ", b));
        if (hanyados) {
            string q = val(cat("udiv i64 ", aa, ", ", bb));
            string neg = val(cat("xor i1 ", na, ", ", nb));
            string mq = val(cat("sub i64 0, ", q));
            return val(cat("select i1 ", neg, ", i64 ", mq, ", i64 ", q));
        }
        string r = val(cat("urem i64 ", aa, ", ", bb));
        string mr = val(cat("sub i64 0, ", r));
        return val(cat("select i1 ", na, ", i64 ", mr, ", i64 ", r));
    }

    // Fix szélességű művelet a tárolt (normalizált, 64 bites) alakon: a túlcsordulás futásidejű hiba.
    string fix_binary(BinOp op, FixInt fx, const string& a, const string& b) {
        const char* pred = nullptr;
        switch (op) {
            case BinOp::Eq: pred = "eq"; break;
            case BinOp::Ne: pred = "ne"; break;
            case BinOp::Lt: pred = fx.is_signed ? "slt" : "ult"; break;
            case BinOp::Le: pred = fx.is_signed ? "sle" : "ule"; break;
            case BinOp::Gt: pred = fx.is_signed ? "sgt" : "ugt"; break;
            case BinOp::Ge: pred = fx.is_signed ? "sge" : "uge"; break;
            default: break;
        }
        if (pred) return val(cat("icmp ", pred, " i64 ", a, ", ", b));
        switch (op) {
            case BinOp::WrapAdd: case BinOp::WrapSub: case BinOp::WrapMul: {
                const char* instr = op == BinOp::WrapAdd ? "add" : op == BinOp::WrapSub ? "sub" : "mul";
                string r = val(cat(instr, " i64 ", a, ", ", b));
                return normalizal(fx, r);
            }
            case BinOp::Add: case BinOp::Sub: case BinOp::Mul:
                if (fx.bits == 64) {
                    // u64 (az i64 az int): túlcsordulás-vizsgálat előjel nélkül
                    if (op == BinOp::Add) {
                        string r = val(cat("add i64 ", a, ", ", b));
                        string tul = val(cat("icmp ult i64 ", r, ", ", a));
                        hiba_ha(tul);
                        return r;
                    }
                    if (op == BinOp::Sub) {
                        string tul = val(cat("icmp ult i64 ", a, ", ", b));
                        hiba_ha(tul);
                        return val(cat("sub i64 ", a, ", ", b));
                    }
                    // a * b túlcsordul, ha a != 0 és (a * b) / a != b
                    string r = val(cat("mul i64 ", a, ", ", b));
                    string nem0 = val(cat("icmp ne i64 ", a, ", 0"));
                    string oszto = val(cat("select i1 ", nem0, ", i64 ", a, ", i64 1"));
                    string q = val(cat("udiv i64 ", r, ", ", oszto));
                    string mas = val(cat("icmp ne i64 ", q, ", ", b));
                    string tul = val(cat("and i1 ", nem0, ", ", mas));
                    hiba_ha(tul);
                    return r;
                } else {
                    // legfeljebb 32 bites operandusok: a 64 bites eredmény pontos, csak a tartomány kérdés
                    const char* instr = op == BinOp::Add ? "add" : op == BinOp::Sub ? "sub" : "mul";
                    string r = val(cat(instr, " i64 ", a, ", ", b));
                    tartomany(fx, r);
                    return r;
                }
            case BinOp::Div: case BinOp::Mod: {
                string nulla_ = val(cat("icmp eq i64 ", b, ", 0"));
                hiba_ha(nulla_);
                if (fx.is_signed) {
                    string r = elojeles_osztas(a, b, op == BinOp::Div);
                    // MIN / -1 nem fér el (a maradék mindig elfér)
                    tartomany(fx, r);
                    return r;
                }
                const char* instr = op == BinOp::Div ? "udiv" : "urem";
                return val(cat(instr, " i64 ", a, ", ", b));
            }
            default: abort();
        }
    }

    // Hiba, ha a (pontos) 64 bites érték nem fér el az f típusban.
    void tartomany(FixInt fx, const string& r) {
        string rossz;
        if (fx.is_signed) {
            string kicsi = val(cat("icmp slt i64 ", r, ", ", fx.min()));
            string nagy = val(cat("icmp sgt i64 ", r, ", ", fx.max()));
            rossz = val(cat("or i1 ", kicsi, ", ", nagy));
        } else rossz = val(cat("icmp ugt i64 ", r, ", ", fx.max()));
        hiba_ha(rossz);
    }

    // Körbeforduló eredmény a tárolt alakra: csonkítás, majd előjeles / nullás kiterjesztés.
    string normalizal(FixInt fx, const string& r) {
        if (fx.bits == 64) return r;
        string t_ = fx.ll();
        string sz = val(cat("trunc i64 ", r, " to ", t_));
        const char* ext = fx.is_signed ? "sext" : "zext";
        return val(cat(ext, " ", t_, " ", sz, " to i64"));
    }

    // Egész típusok közti átváltás tartomány-ellenőrzéssel (mint a natív kódban).
    string atvalt(const string& v, const Ty& honnan, const Ty& hova) {
        auto u64_ = [](const Ty& t_) { return t_.k == TyK::Fixed && !t_.fix.is_signed && t_.fix.bits == 64; };
        if (hova.k == TyK::Int) {
            if (u64_(honnan)) { string rossz = val(cat("icmp slt i64 ", v, ", 0")); hiba_ha(rossz); }
        } else if (hova.k == TyK::Fixed && hova.fix.bits == 64) {
            if (elojeles(honnan)) { string rossz = val(cat("icmp slt i64 ", v, ", 0")); hiba_ha(rossz); }
        } else if (hova.k == TyK::Fixed) {
            if (u64_(honnan)) { string rossz = val(cat("icmp ugt i64 ", v, ", ", hova.fix.max())); hiba_ha(rossz); }
            else tartomany(hova.fix, v);
        } else { fprintf(stderr, "BPF-ben nem támogatott átváltás\n"); abort(); }
        return v;
    }

    string rt_call(const string& func, const vector<TExpr>& args, const Ty& ret) {
        if (func == "math_abs_int") {
            string v = expr(args[0]);
            string neg = val(cat("icmp slt i64 ", v, ", 0"));
            string m = val(cat("sub i64 0, ", v));
            return val(cat("select i1 ", neg, ", i64 ", m, ", i64 ", v));
        }
        if (func == "math_min_int" || func == "math_max_int") {
            string a = expr(args[0]);
            string b = expr(args[1]);
            const char* pred = func == "math_min_int" ? "slt" : "sgt";
            string c = val(cat("icmp ", pred, " i64 ", a, ", ", b));
            return val(cat("select i1 ", c, ", i64 ", a, ", i64 ", b));
        }
        if (func == "bpf_gyuru_kuld") {
            // a rekord mezői nagy végű sorrendben a veremre, onnan a gyűrűpufferbe
            size_t idx = args[0].i;
            RecordId rid = *p.bpf_mapok[idx].gyuru;
            const TRecord& rec = p.records[rid];
            string ertek = expr(args[1]);
            string rec_ll = ll(p, args[1].ty);
            uint32_t meret = rec.meret();
            string buf = alloca_(cat("[", meret, " x i8]"));
            uint32_t eltolas = 0;
            for (size_t i = 0; i < rec.fields.size(); i++) {
                FixInt fx = rec.fields[i].second.fix;
                string tt = fx.ll();
                string v = val(cat("extractvalue ", rec_ll, " ", ertek, ", ", i));
                string x = fx.bits == 64 ? v : val(cat("trunc i64 ", v, " to ", tt));
                if (fx.bits > 8) x = val(cat("call ", tt, " @llvm.bswap.", tt, "(", tt, " ", x, ")"));
                string hely = val(cat("getelementptr i8, ptr ", buf, ", i64 ", eltolas));
                line(cat("store ", tt, " ", x, ", ptr ", hely, ", align 1"));
                eltolas += fx.bits / 8;
            }
            string map = map_symbol(idx);
            line(cat("call i64 inttoptr (i64 ", RINGBUF_OUTPUT, " to ptr)(ptr ", map, ", ptr ", buf, ", i64 ", meret, ", i64 0)"));
            return "";
        }
        if (func == "bpf_map_olvas" || func == "bpf_map_van" || func == "bpf_map_ir" || func == "bpf_map_torol") {
            size_t idx = args[0].i;
            const BpfMap& m = p.bpf_mapok[idx];
            Ty kulcs_ty = m.kulcs, ertek_ty = m.ertek;
            string map = map_symbol(idx);
            string key = expr(args[1]);
            string kp = tarol(key, kulcs_ty);
            if (func == "bpf_map_ir") {
                string v = expr(args[2]);
                string vp = tarol(v, ertek_ty);
                line(cat("call i64 inttoptr (i64 ", MAP_UPDATE, " to ptr)(ptr ", map, ", ptr ", kp, ", ptr ", vp, ", i64 0)"));
                return "";
            }
            if (func == "bpf_map_torol") {
                line(cat("call i64 inttoptr (i64 ", MAP_DELETE, " to ptr)(ptr ", map, ", ptr ", kp, ")"));
                return "";
            }
            string ptr = val(cat("call ptr inttoptr (i64 ", MAP_LOOKUP, " to ptr)(ptr ", map, ", ptr ", kp, ")"));
            string van = val(cat("icmp ne ptr ", ptr, ", null"));
            if (func == "bpf_map_van") return van;
            // hiányzó kulcs: 0 (false)
            string olvas = lab("map.olvas"), vege = lab("map.vege");
            string elotte = current;
            term(cat("br i1 ", van, ", label %", olvas, ", label %", vege));
            block_start(olvas);
            string ertek = betolt(ptr, ertek_ty);
            string honnan = current;
            term("br label %" + vege);
            block_start(vege);
            string t_ = ll(p, ret);
            return val(cat("phi ", t_, " [ ", nulla(ret), ", %", elotte, " ], [ ", ertek, ", %", honnan, " ]"));
        }
        fprintf(stderr, "a képesség-ellenőrző kiszűri: %s\n", func.c_str());
        abort();
    }

    // Érték veremre írása a map-hívásokhoz (a map kulcs- / értékméretében).
    string tarol(const string& v, const Ty& t_) {
        uint32_t bits = bpf_map_meret(t_) * 8;
        string hely = alloca_(cat("i", bits));
        string x;
        if (t_.k == TyK::Bool) x = val(cat("zext i1 ", v, " to i8"));
        else if (bits == 64) x = v;
        else x = val(cat("trunc i64 ", v, " to i", bits));
        line(cat("store i", bits, " ", x, ", ptr ", hely));
        return hely;
    }

    // Érték olvasása a map által adott címről.
    string betolt(const string& ptr, const Ty& t_) {
        uint32_t bits = bpf_map_meret(t_) * 8;
        string x = val(cat("load i", bits, ", ptr ", ptr));
        if (t_.k == TyK::Bool) return val(cat("icmp ne i8 ", x, ", 0"));
        if (bits == 64) return x;
        const char* ext = elojeles(t_) ? "sext" : "zext";
        return val(cat(ext, " i", bits, " ", x, " to i64"));
    }

    // A környezet egy 32 bites mezője (XDP: `struct xdp_md`) 64 bitre bővítve.
    string ctx_u32(const string& ctx, uint32_t off) {
        string pp = val(cat("getelementptr i8, ptr ", ctx, ", i64 ", off));
        string x = val(cat("load i32, ptr ", pp));
        return val(cat("zext i32 ", x, " to i64"));
    }

    string bpf(const BpfOp& op, const vector<TExpr>& args, const Ty& ret) {
        (void)ret;
        auto helper = [](int64_t id) { return cat("call i64 inttoptr (i64 ", id, " to ptr)()"); };
        switch (op.k) {
            case BpfOpK::Hossz: {
                string ctx = expr(args[0]);
                string d = ctx_u32(ctx, 0);
                string v = ctx_u32(ctx, 4);
                return val(cat("sub i64 ", v, ", ", d));
            }
            case BpfOpK::Felulet: { string ctx = expr(args[0]); return ctx_u32(ctx, 12); }
            case BpfOpK::Mezo: {
                string ctx = expr(args[0]);
                int64_t off = args[1].i;
                string pp = val(cat("getelementptr i8, ptr ", ctx, ", i64 ", off));
                uint32_t bits = op.n * 8;
                string x = val(cat("load volatile i", bits, ", ptr ", pp, ", align ", op.n));
                if (bits == 64) return x;
                const char* ext = op.b ? "sext" : "zext";
                return val(cat(ext, " i", bits, " ", x, " to i64"));
            }
            case BpfOpK::Pid: {
                string x = val(helper(GET_CURRENT_PID_TGID));
                return val(cat("lshr i64 ", x, ", 32"));
            }
            case BpfOpK::Ido: return val(helper(KTIME_GET_NS));
            case BpfOpK::Uid: {
                string x = val(helper(GET_CURRENT_UID_GID));
                return val(cat("and i64 ", x, ", 4294967295"));
            }
            case BpfOpK::Arg: {
                string ctx = expr(args[0]);
                string pp = val(cat("getelementptr i8, ptr ", ctx, ", i64 ", (uint64_t)op.n * 8));
                // a környezet mezője egyetlen, teljes szélességű olvasással (a kernel a darabolt olvasást elutasítja)
                return val(cat("load volatile i64, ptr ", pp, ", align 8"));
            }
            case BpfOpK::ScxSorba: {
                // enqueue(p, enq_flags): a feladat a sorba, az alapértelmezett időszelettel (20 ms)
                string ctx = expr(args[0]);
                string feladat = val(cat("load volatile ptr, ptr ", ctx, ", align 8"));
                string p1 = val(cat("getelementptr i8, ptr ", ctx, ", i64 8"));
                string jelzok = val(cat("load volatile i64, ptr ", p1, ", align 8"));
                int64_t sor_ = op.b ? INT64_MIN + 2 : INT64_MIN + 1;
                val(cat("call i64 @\"aur.kfunc.scx_bpf_dsq_insert\"(ptr ", feladat, ", i64 ", sor_, ", i64 20000000, i64 ", jelzok, ")"));
                return "0";
            }
            case BpfOpK::Utvonal: {
                // &file->f_path (az eltolás a futó kernel BTF-jéből), majd bpf_d_path a veremre
                string ctx = expr(args[0]);
                string pp = val(cat("getelementptr i8, ptr ", ctx, ", i64 ", (uint64_t)op.n * 8));
                string fajl = val(cat("load volatile ptr, ptr ", pp, ", align 8"));
                string off = val(cat("ptrtoint ptr ", btf_mezo_symbol("file", "f_path"), " to i64"));
                string ut = val(cat("getelementptr i8, ptr ", fajl, ", i64 ", off));
                string buf = alloca_(cat("[", UT_MERET, " x i8]"));
                string n = val(cat("call i64 @\"aur.kfunc.bpf_path_d_path\"(ptr ", ut, ", ptr ", buf, ", i64 ", UT_MERET, ")"));
                string a = val(cat("insertvalue { ptr, i64 } undef, ptr ", buf, ", 0"));
                return val(cat("insertvalue { ptr, i64 } ", a, ", i64 ", n, ", 1"));
            }
            case BpfOpK::UtVegzodik: case BpfOpK::UtKezdodik: {
                string ut = expr(args[0]);
                const string& minta = args[1].s;
                int64_t l = (int64_t)minta.size();
                string buf = val(cat("extractvalue { ptr, i64 } ", ut, ", 0"));
                string n = val(cat("extractvalue { ptr, i64 } ", ut, ", 1"));
                // n: a bpf_d_path eredménye (a záró nullával együtt); érvényes, ha l < n <= méret
                string eredmeny = alloca_("i1");
                line(cat("store i1 false, ptr ", eredmeny));
                string vizsgal = lab("ut.vizsgal"), vege = lab("ut.vege");
                string nagy = val(cat("icmp sgt i64 ", n, ", ", l));
                string kicsi = val(cat("icmp sle i64 ", n, ", ", UT_MERET));
                string jo = val(cat("and i1 ", nagy, ", ", kicsi));
                term(cat("br i1 ", jo, ", label %", vizsgal, ", label %", vege));
                block_start(vizsgal);
                string kezd = op.k == BpfOpK::UtVegzodik ? val(cat("sub i64 ", n, ", ", l + 1)) : "0";
                string egyezik = "true";
                for (size_t i = 0; i < minta.size(); i++) {
                    string hely = val(cat("add i64 ", kezd, ", ", i));
                    string pp = val(cat("getelementptr i8, ptr ", buf, ", i64 ", hely));
                    string b = val(cat("load i8, ptr ", pp));
                    string e_ = val(cat("icmp eq i8 ", b, ", ", (int)(int8_t)minta[i]));
                    egyezik = val(cat("and i1 ", egyezik, ", ", e_));
                }
                line(cat("store i1 ", egyezik, ", ptr ", eredmeny));
                term("br label %" + vege);
                block_start(vege);
                return val(cat("load i1, ptr ", eredmeny));
            }
            case BpfOpK::Cpu: {
                string x = val(helper(GET_SMP_PROCESSOR_ID));
                return val(cat("and i64 ", x, ", 4294967295"));
            }
            case BpfOpK::Veletlen: {
                string x = val(helper(GET_PRANDOM_U32));
                return val(cat("and i64 ", x, ", 4294967295"));
            }
            case BpfOpK::Olvas: fprintf(stderr, "a csomag olvasása csak else-ággal állhat\n"); abort();
        }
        abort();
    }

    // `kif else => kezelo`: a BPF-ben csak a csomagolvasás (`Rekord.olvas(cs, i)`) adhat hibát.
    string else_expr(const TExpr& value, const ElseHandler& handler, const Ty& ty) {
        if (value.kind != XK::Bpf || value.bpfop.k != BpfOpK::Olvas) { fprintf(stderr, "BPF-ben csak a csomagolvasás adhat hibát\n"); abort(); }
        RecordId rid = value.bpfop.rid;
        const vector<TExpr>& args = value.args;
        Ty rec_ty = Ty::Record(rid, p.records[rid].name);
        string rec_ll = ll(p, rec_ty);
        optional<string> eredmeny;
        if (ty.k != TyK::Void) eredmeny = alloca_(ll(p, ty));
        string rossz = lab("olvas.hiba"), vege = lab("olvas.vege");

        // határellenőrzés a kernel ellenőrzője által elfogadott alakban: adat + eltolás + méret > adat_vége → hiba
        string ctx = expr(args[0]);
        string off = expr(args[1]);
        string d32 = val(cat("load i32, ptr ", ctx));
        string ep = val(cat("getelementptr i8, ptr ", ctx, ", i64 4"));
        string e32 = val(cat("load i32, ptr ", ep));
        string d64 = val(cat("zext i32 ", d32, " to i64"));
        string e64 = val(cat("zext i32 ", e32, " to i64"));
        string adat = val(cat("inttoptr i64 ", d64, " to ptr"));
        string veg = val(cat("inttoptr i64 ", e64, " to ptr"));
        string tul = val(cat("icmp ugt i64 ", off, ", 65535"));
        string jo_off = lab("olvas.off");
        term(cat("br i1 ", tul, ", label %", rossz, ", label %", jo_off));
        block_start(jo_off);
        uint32_t meret = p.records[rid].meret();
        string kezd = val(cat("getelementptr i8, ptr ", adat, ", i64 ", off));
        string vegso = val(cat("getelementptr i8, ptr ", kezd, ", i64 ", meret));
        string kilog = val(cat("icmp ugt ptr ", vegso, ", ", veg));
        string olvas = lab("olvas");
        term(cat("br i1 ", kilog, ", label %", rossz, ", label %", olvas));

        // a mezők: nagy végű (hálózati) bájtsorrendből
        block_start(olvas);
        string acc = "undef";
        uint32_t eltolas = 0;
        auto mezok = p.records[rid].fields;
        for (size_t i = 0; i < mezok.size(); i++) {
            FixInt fx = mezok[i].second.fix;
            string tt = fx.ll();
            string pp = val(cat("getelementptr i8, ptr ", kezd, ", i64 ", eltolas));
            string x = val(cat("load ", tt, ", ptr ", pp, ", align 1"));
            if (fx.bits > 8) x = val(cat("call ", tt, " @llvm.bswap.", tt, "(", tt, " ", x, ")"));
            string x64;
            if (fx.bits == 64) x64 = x;
            else { const char* ext = fx.is_signed ? "sext" : "zext"; x64 = val(cat(ext, " ", tt, " ", x, " to i64")); }
            acc = val(cat("insertvalue ", rec_ll, " ", acc, ", i64 ", x64, ", ", i));
            eltolas += fx.bits / 8;
        }
        if (eredmeny) line(cat("store ", rec_ll, " ", acc, ", ptr ", *eredmeny));
        term("br label %" + vege);

        // hibaág: a kezelő
        block_start(rossz);
        if (!handler.block) {
            string v = expr(*handler.expr);
            if (eredmeny && handler.expr->ty.k != TyK::Void) line(cat("store ", ll(p, ty), " ", v, ", ptr ", *eredmeny));
        } else {
            block(handler.stmts);
            if (handler.last && !terminated) {
                string val_ = expr(*handler.last);
                if (eredmeny) line(cat("store ", ll(p, ty), " ", val_, ", ptr ", *eredmeny));
            }
        }
        if (!terminated) term("br label %" + vege);
        block_start(vege);
        if (eredmeny) return val(cat("load ", ll(p, ty), ", ptr ", *eredmeny));
        return "";
    }
};

// A program belépési pontja: a környezettel hívja az Aurela-függvényt, és a hibajelzőt vizsgálja.
string belepo(const TProgram& p, size_t index, const BpfProgram& prog, Dbg& dbg) {
    bool xdp = prog.tipus == "xdp";
    size_t sor = elso_sor(find_fn(p, prog.func));
    size_t sp = dbg.alprogram(p, prog.func, cat("aurela_prog_", index), sor, true);
    size_t hely = dbg.hely(sor, sp);
    string b;
    b += cat("define i64 @\"aurela_prog_", index, "\"(ptr %ctx) #1 section \"", bpf_szekcio(index), "\" !dbg !", sp, " {\nentry:\n");
    b += "  %hiba = alloca i8\n  store i8 0, ptr %hiba\n";
    b += cat("  %r = call i64 ", fn_symbol(prog.func), "(ptr %hiba, ptr %ctx), !dbg !", hely, "\n");
    b += "  %h = load i8, ptr %hiba\n  %rossz = icmp ne i8 %h, 0\n";
    b += "  br i1 %rossz, label %megszakit, label %kesz\nmegszakit:\n  ret i64 0\nkesz:\n";
    if (prog.tipus.compare(0, 4, "lsm/") == 0) {
        // megfigyelő mód: az LSM-program sosem tagad meg semmit (0 = engedélyezve)
        b += "  ret i64 0\n}\n";
    } else if (xdp) {
        // az XDP-döntés 0 … 4 lehet; más érték: megszakítás (XDP_ABORTED)
        b += "  %tul = icmp ugt i64 %r, 4\n  %d = select i1 %tul, i64 0, i64 %r\n  ret i64 %d\n}\n";
    } else b += "  ret i64 %r\n}\n";
    return b;
}

// ---- ELF-olvasás ----
optional<uint16_t> u16_at(const vector<uint8_t>& b, size_t i) {
    if (i + 2 > b.size() || i + 2 < i) return std::nullopt;
    return (uint16_t)(b[i] | (b[i + 1] << 8));
}
optional<uint32_t> u32_at_p(const uint8_t* b, size_t n, size_t i) {
    if (i + 4 > n || i + 4 < i) return std::nullopt;
    uint32_t v; memcpy(&v, b + i, 4); return v;
}
optional<uint32_t> u32_at(const vector<uint8_t>& b, size_t i) { return u32_at_p(b.data(), b.size(), i); }
optional<uint64_t> u64_at(const vector<uint8_t>& b, size_t i) {
    if (i + 8 > b.size() || i + 8 < i) return std::nullopt;
    uint64_t v; memcpy(&v, b.data() + i, 8); return v;
}

struct Szek {
    string nev;
    uint32_t tipus = 0;
    size_t offset = 0, meret = 0;
    uint32_t link = 0, info = 0;
};

// A .BTF.ext egy blokkjának (func_info / line_info) rekordjai a megadott nevű szekcióhoz.
vector<vector<uint32_t>> btf_ext_rekordok(const vector<uint8_t>& btf, const vector<uint8_t>& ext, size_t resz_off, size_t resz_len, const string& szekcio, size_t mezok) {
    vector<vector<uint32_t>> ki;
    auto bhdr = u32_at(btf, 4), str_off = u32_at(btf, 16), ehdr = u32_at(ext, 4);
    if (!bhdr || !str_off || !ehdr) return ki;
    size_t strtab = (size_t)*bhdr + *str_off;
    auto nev_at = [&](size_t o) -> string {
        size_t from = strtab + o;
        if (from > btf.size()) return "";
        size_t e = from;
        while (e < btf.size() && btf[e] != 0) e++;
        return string(btf.begin() + from, btf.begin() + e);
    };
    size_t kezd = (size_t)*ehdr + resz_off;
    size_t veg = kezd + resz_len;
    auto rec_o = u32_at(ext, kezd);
    if (!rec_o) return ki;
    size_t rec = *rec_o;
    size_t i = kezd + 4;
    while (i + 8 <= veg) {
        auto sn = u32_at(ext, i), db = u32_at(ext, i + 4);
        if (!sn || !db) break;
        i += 8;
        bool sajat = nev_at(*sn) == szekcio;
        for (size_t k = 0; k < *db; k++) {
            size_t a = i + k * rec;
            if (sajat) {
                vector<uint32_t> r;
                for (size_t m = 0; m < mezok; m++) if (auto v = u32_at(ext, a + m * 4)) r.push_back(*v);
                if (r.size() == mezok) { r[0] /= 8; ki.push_back(r); }  // bájteltolás → utasítás sorszáma
            }
        }
        i += (size_t)*db * rec;
    }
    return ki;
}

optional<uint32_t> parse_u32(const string& s) {
    size_t i = 0;
    if (i < s.size() && s[i] == '+') i++;
    if (i >= s.size()) return std::nullopt;
    uint64_t v = 0;
    for (; i < s.size(); i++) {
        if (s[i] < '0' || s[i] > '9') return std::nullopt;
        v = v * 10 + (s[i] - '0');
        if (v > 0xFFFFFFFFull) return std::nullopt;
    }
    return (uint32_t)v;
}

bool elotag(const string& s, const char* pre, string& rest) {
    size_t n = strlen(pre);
    if (s.compare(0, n, pre) != 0) return false;
    rest = s.substr(n);
    return true;
}

string cstr(const string& nev, const string& s, string& out) {
    string enc;
    for (unsigned char b : s) {
        if (isalnum(b) || strchr(" ._/-:", b)) { if (b == 0) enc += "\\00"; else enc += (char)b; }
        else { char buf[8]; snprintf(buf, sizeof buf, "\\%02X", b); enc += buf; }
    }
    out += cat("@\"", nev, "\" = private constant [", s.size() + 1, " x i8] c\"", enc, "\\00\"\n");
    return "@\"" + nev + "\"";
}

}  // namespace

string bpf_szekcio(size_t index) { return cat("aurela/", index); }

// Egy kulcs vagy érték mérete a mapben (bájt): int 8, u8 … u64 a szélessége, bool 1.
uint32_t bpf_map_meret(const Ty& t) {
    if (t.k == TyK::Fixed) return t.fix.bits / 8;
    if (t.k == TyK::Bool) return 1;
    return 8;
}

string bpf_emit(const TProgram& p) {
    Dbg dbg(p);
    string out;
    out += "; Aurela BPF-programok\n";
    out += "target triple = \"bpf\"\n\n";
    for (size_t i = 0; i < p.bpf_mapok.size(); i++) out += cat(map_symbol(i), " = external global i8\n");
    out += cat(btf_mezo_symbol("file", "f_path"), " = external global i8\n");
    // kernelfüggvény (kfunc): a betöltő a futó kernel BTF-azonosítójával hívja
    out += "declare i64 @\"aur.kfunc.bpf_path_d_path\"(ptr, ptr, i64)\n";
    out += "declare i64 @\"aur.kfunc.scx_bpf_dsq_insert\"(ptr, i64, i64, i64)\n";
    out += '\n';

    // a programokból elérhető függvények
    std::set<string> emitted;
    string functions;
    for (auto& prog : p.bpf_programok) {
        vector<string> work{prog.func};
        while (!work.empty()) {
            string sym = work.back();
            work.pop_back();
            if (!emitted.insert(sym).second) continue;
            const TFunction& f = find_fn(p, sym);
            for (auto& s : f.body)
                visit_stmt(s, [&](const TExpr& e) { if (e.kind == XK::Call) work.push_back(e.s); });
            FnEmit fe(p, f, dbg);
            functions += fe.emit();
            functions += '\n';
        }
    }
    out += functions;
    for (size_t i = 0; i < p.bpf_programok.size(); i++) {
        out += belepo(p, i, p.bpf_programok[i], dbg);
        out += '\n';
    }
    out += "declare i16 @llvm.bswap.i16(i16)\ndeclare i32 @llvm.bswap.i32(i32)\ndeclare i64 @llvm.bswap.i64(i64)\n";
    out += CTPOP_DECL;
    out += '\n';
    out += "attributes #0 = { alwaysinline nounwind }\nattributes #1 = { nounwind }\n";
    dbg.kiir(out);
    return out;
}

// Az ELF64 (kis végű) objektumból a `aurela/<n>` szekciók kódja és áthelyezései.
Objektum bpf_objektum(const vector<uint8_t>& elf, size_t programszam) {
    auto hibas = [] { return StrHiba{"a BPF-objektum (ELF) nem értelmezhető"}; };
    if (elf.size() < 6 || memcmp(elf.data(), "\x7f" "ELF", 4) != 0 || elf[4] != 2 || elf[5] != 1) throw hibas();
    auto shoff_o = u64_at(elf, 0x28);
    auto shentsize_o = u16_at(elf, 0x3A), shnum_o = u16_at(elf, 0x3C), shstrndx_o = u16_at(elf, 0x3E);
    if (!shoff_o || !shentsize_o || !shnum_o || !shstrndx_o) throw hibas();
    size_t shoff = *shoff_o, shentsize = *shentsize_o, shnum = *shnum_o, shstrndx = *shstrndx_o;
    struct Nyers { uint32_t nev, tipus; size_t offset, meret; uint32_t link, info; };
    vector<Nyers> nyers;
    for (size_t i = 0; i < shnum; i++) {
        size_t h = shoff + i * shentsize;
        auto a = u32_at(elf, h), b = u32_at(elf, h + 4);
        auto c = u64_at(elf, h + 24), d = u64_at(elf, h + 32);
        auto e = u32_at(elf, h + 40), f = u32_at(elf, h + 44);
        if (!a || !b || !c || !d || !e || !f) throw hibas();
        nyers.push_back({*a, *b, (size_t)*c, (size_t)*d, *e, *f});
    }
    if (shstrndx >= nyers.size()) throw hibas();
    size_t stroff = nyers[shstrndx].offset, strmeret = nyers[shstrndx].meret;
    auto nev_at = [&](size_t tabla_off, size_t tabla_meret, size_t i) -> string {
        if (tabla_off + tabla_meret > elf.size() || tabla_off + tabla_meret < tabla_off) return "";
        if (i > tabla_meret) return "";
        size_t e = i;
        while (e < tabla_meret && elf[tabla_off + e] != 0) e++;
        return string(elf.begin() + tabla_off + i, elf.begin() + tabla_off + e);
    };
    vector<Szek> szekciok;
    for (auto& n : nyers) szekciok.push_back({nev_at(stroff, strmeret, n.nev), n.tipus, n.offset, n.meret, n.link, n.info});

    // a nem beágyazott függvények a .text-be kerülnének: ilyennek nem szabad lennie
    for (auto& s : szekciok) if (s.nev == ".text" && s.meret > 0) throw StrHiba{"belső hiba: egy BPF-függvény nem ágyazódott be a programba"};
    for (auto& s : szekciok)
        if ((s.nev.compare(0, 7, ".rodata") == 0 || s.nev.compare(0, 5, ".data") == 0 || s.nev.compare(0, 4, ".bss") == 0) && s.meret > 0)
            throw StrHiba{"belső hiba: a BPF-kód adatszekciót használna (" + s.nev + ")"};

    auto szek = [&](const string& nev) -> optional<vector<uint8_t>> {
        for (auto& s : szekciok)
            if (s.nev == nev) {
                if (s.offset + s.meret > elf.size() || s.offset + s.meret < s.offset) return std::nullopt;
                return vector<uint8_t>(elf.begin() + s.offset, elf.begin() + s.offset + s.meret);
            }
        return std::nullopt;
    };

    Objektum obj;
    for (size_t n = 0; n < programszam; n++) {
        string nev = bpf_szekcio(n);
        size_t idx = 0;
        bool talalt = false;
        for (size_t i = 0; i < szekciok.size(); i++) if (szekciok[i].nev == nev) { idx = i; talalt = true; break; }
        if (!talalt) throw StrHiba{"belső hiba: hiányzik a(z) '" + nev + "' szekció a BPF-objektumból"};
        const Szek& sz = szekciok[idx];
        if (sz.offset + sz.meret > elf.size()) throw hibas();
        ProgKod pk;
        pk.kod.assign(elf.begin() + sz.offset, elf.begin() + sz.offset + sz.meret);
        // SHT_REL = 9: az info a célszekció sorszáma, a link a szimbólumtábla
        for (auto& rel : szekciok) {
            if (!(rel.tipus == 9 && rel.info == idx)) continue;
            if (rel.link >= szekciok.size()) throw hibas();
            const Szek& symtab = szekciok[rel.link];
            if (symtab.link >= szekciok.size()) throw hibas();
            const Szek& strtab = szekciok[symtab.link];
            for (size_t k = 0; k < rel.meret / 16; k++) {
                size_t r = rel.offset + k * 16;
                auto hely_o = u64_at(elf, r), info_o = u64_at(elf, r + 8);
                if (!hely_o || !info_o) throw hibas();
                uint64_t hely = *hely_o, info = *info_o;
                size_t sym = (size_t)(info >> 32);
                uint32_t tipus = (uint32_t)info;
                size_t s = symtab.offset + sym * 24;
                auto sn = u32_at(elf, s);
                if (!sn) throw hibas();
                string snev = nev_at(strtab.offset, strtab.meret, *sn);
                // R_BPF_64_64 = 1: ld_imm64 egy szimbólumra: map vagy kernelstruktúra-mező
                string rest;
                optional<uint32_t> map;
                if (elotag(snev, "aur.map.", rest)) map = parse_u32(rest);
                // R_BPF_64_32 = 10: hívás egy külső függvényre – kfunc (a betöltő a kernel BTF-jéből oldja fel)
                if (tipus == 10 && elotag(snev, "aur.kfunc.", rest)) {
                    string kn = "kfunc:" + rest;
                    auto it = std::find(obj.mezok.begin(), obj.mezok.end(), kn);
                    size_t kk;
                    if (it != obj.mezok.end()) kk = it - obj.mezok.begin();
                    else { obj.mezok.push_back(kn); kk = obj.mezok.size() - 1; }
                    pk.athelyezes.emplace_back((uint32_t)(hely / 8), MEZO_JEL | (uint32_t)kk);
                    continue;
                }
                if (tipus == 1 && elotag(snev, "aur.btf.", rest)) {
                    auto it = std::find(obj.mezok.begin(), obj.mezok.end(), rest);
                    size_t kk;
                    if (it != obj.mezok.end()) kk = it - obj.mezok.begin();
                    else { obj.mezok.push_back(rest); kk = obj.mezok.size() - 1; }
                    pk.athelyezes.emplace_back((uint32_t)(hely / 8), MEZO_JEL | (uint32_t)kk);
                    continue;
                }
                if (tipus == 1 && map) pk.athelyezes.emplace_back((uint32_t)(hely / 8), *map);
                else throw StrHiba{cat("belső hiba: nem támogatott áthelyezés a BPF-kódban ('", snev, "', típus ", tipus, ")")};
            }
        }
        // hibakeresési információ (ha a clang készített BTF-et)
        auto btf = szek(".BTF");
        auto ext = szek(".BTF.ext");
        if (btf && ext) {
            auto fo = u32_at(*ext, 8), fl = u32_at(*ext, 12), lo = u32_at(*ext, 16), ll_ = u32_at(*ext, 20);
            if (fo && fl && lo && ll_) {
                for (auto& r : btf_ext_rekordok(*btf, *ext, *fo, *fl, nev, 2)) pk.func_info.push_back({r[0], r[1]});
                for (auto& r : btf_ext_rekordok(*btf, *ext, *lo, *ll_, nev, 4)) pk.line_info.push_back({r[0], r[1], r[2], r[3]});
            }
        }
        obj.programok.push_back(std::move(pk));
    }
    if (auto b = szek(".BTF")) obj.btf = *b;
    return obj;
}

// A futtatókörnyezet `bpf` rétegének táblái (`aur_bpf_programok`, `aur_bpf_mapok`).
string bpf_tabla_ir(const TProgram& p, const Objektum& obj) {
    string out = "\n; BPF-programok és -mapek (a runtime/bpf.c tölti be)\n";
    string btf;
    for (uint8_t b : obj.btf) { char buf[8]; snprintf(buf, sizeof buf, "\\%02X", b); btf += buf; }
    out += cat("@aur_bpf_btf = constant [", obj.btf.size(), " x i8] c\"", btf, "\"\n");
    out += cat("@aur_bpf_btf_meret = constant i64 ", obj.btf.size(), "\n");
    vector<string> mezo_nevek;
    for (size_t k = 0; k < obj.mezok.size(); k++) mezo_nevek.push_back("ptr " + cstr(cat("aur.bpf.mezo.", k), obj.mezok[k], out));
    out += cat("@aur_bpf_mezok = constant [", mezo_nevek.size(), " x ptr] [", join(mezo_nevek, ", "), "]\n");
    auto tomb = [&](const string& nev, const vector<uint32_t>& xs) -> string {
        if (xs.empty()) return "null";
        vector<string> e;
        for (auto x : xs) e.push_back(cat("i32 ", x));
        out += cat("@\"", nev, "\" = private constant [", e.size(), " x i32] [", join(e, ", "), "]\n");
        return "@\"" + nev + "\"";
    };
    vector<string> sorok;
    for (size_t i = 0; i < p.bpf_programok.size() && i < obj.programok.size(); i++) {
        auto& prog = p.bpf_programok[i];
        auto& k = obj.programok[i];
        string bajtok;
        for (uint8_t b : k.kod) { char buf[8]; snprintf(buf, sizeof buf, "\\%02X", b); bajtok += buf; }
        out += cat("@\"aur.bpf.kod.", i, "\" = private constant [", k.kod.size(), " x i8] c\"", bajtok, "\"\n");
        string rel;
        if (k.athelyezes.empty()) rel = "null";
        else {
            vector<string> elemek;
            for (auto& [u, m] : k.athelyezes) { elemek.push_back(cat("i64 ", u)); elemek.push_back(cat("i64 ", m)); }
            out += cat("@\"aur.bpf.rel.", i, "\" = private constant [", elemek.size(), " x i64] [", join(elemek, ", "), "]\n");
            rel = cat("@\"aur.bpf.rel.", i, "\"");
        }
        string tipus = cstr(cat("aur.bpf.tipus.", i), prog.tipus, out);
        string nev = cstr(cat("aur.bpf.nev.", i), prog.func, out);
        vector<uint32_t> fi_v, li_v;
        for (auto& a : k.func_info) for (auto x : a) fi_v.push_back(x);
        for (auto& a : k.line_info) for (auto x : a) li_v.push_back(x);
        string fi = tomb(cat("aur.bpf.fi.", i), fi_v);
        string li = tomb(cat("aur.bpf.li.", i), li_v);
        sorok.push_back(cat("{ ptr, i64, ptr, i64, ptr, ptr, ptr, i64, ptr, i64 } { ptr @\"aur.bpf.kod.", i, "\", i64 ", k.kod.size() / 8, ", ptr ", rel, ", i64 ", k.athelyezes.size(),
                            ", ptr ", tipus, ", ptr ", nev, ", ptr ", fi, ", i64 ", k.func_info.size(), ", ptr ", li, ", i64 ", k.line_info.size(), " }"));
    }
    out += cat("@aur_bpf_programok = constant [", sorok.size(), " x { ptr, i64, ptr, i64, ptr, ptr, ptr, i64, ptr, i64 }] [", join(sorok, ", "), "]\n");
    out += cat("@aur_bpf_programszam = constant i64 ", sorok.size(), "\n");
    vector<string> mapok;
    for (size_t i = 0; i < p.bpf_mapok.size(); i++) {
        auto& m = p.bpf_mapok[i];
        string nev = cstr(cat("aur.bpf.map.", i), m.nev, out);
        // jelzők: 1 = előjeles kulcs, 2 = előjeles érték, 4 = bool kulcs, 8 = u64 kulcs, 16 = gyűrűpuffer
        bool u64_kulcs = m.kulcs.k == TyK::Fixed && m.kulcs.fix.bits == 64 && !m.kulcs.fix.is_signed;
        int64_t jelzok = (int64_t)elojeles(m.kulcs) | ((int64_t)elojeles(m.ertek) << 1) | ((int64_t)(m.kulcs.k == TyK::Bool) << 2)
                       | ((int64_t)u64_kulcs << 3) | ((int64_t)m.gyuru.has_value() << 4);
        mapok.push_back(cat("{ i64, i64, i64, i64, ptr } { i64 ", bpf_map_meret(m.kulcs), ", i64 ", bpf_map_meret(m.ertek), ", i64 ", m.max, ", i64 ", jelzok, ", ptr ", nev, " }"));
    }
    out += cat("@aur_bpf_mapok = constant [", mapok.size(), " x { i64, i64, i64, i64, ptr }] [", join(mapok, ", "), "]\n");
    out += cat("@aur_bpf_mapszam = constant i64 ", mapok.size(), "\n");
    return out;
}
