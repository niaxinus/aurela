// GPU-kód generálása (SPIR-V-re szánt LLVM IR) – a Rust `gpu.rs` második fele.
#include <cstring>
#include <set>
#include <map>
#include "codegen_int.hpp"

namespace {

// Hibafajták a hibarekeszben (a futtatókörnyezet `gpu_hiba` függvénye ugyanígy értelmezi).
constexpr int64_t H_OSZTAS_NULLA = 1, H_OSZTAS_TUL = 2, H_TULCSORDULAS = 3, H_ATVALT = 4, H_ATVALT_FLOAT = 5, H_ATVALT_F32 = 6;

const TFunction& find_fn(const TProgram& p, const string& sym) {
    for (auto& f : p.functions) if (f.symbol == sym) return f;
    fprintf(stderr, "ismeretlen függvény: %s\n", sym.c_str());
    abort();
}

// Egy rekordtípus mezőinek típusai (a GPU-n a rekord a mezőire mutató pointer).
vector<Ty> mezok(const TProgram& p, const Ty& t) {
    vector<Ty> r;
    if (t.k == TyK::Record) for (auto& [n, ft] : p.records[t.id].fields) r.push_back(ft);
    return r;
}

string ll(const Ty& t) {
    switch (t.k) {
        case TyK::Int: case TyK::Fixed: return "i64";
        case TyK::Float: return "double";
        case TyK::F32: return "float";
        case TyK::Bool: return "i1";
        case TyK::Void: return "void";
        case TyK::Record: return "ptr addrspace(1)";
        default: fprintf(stderr, "nem GPU-típus\n"); abort();
    }
}

string gpu_symbol(const string& symbol) { return "@\"g." + symbol + "\""; }

// Az elkapott változók (lambdánál) a GPU-függvény első paraméterei.
vector<Ty> captures(const TFunction& f) {
    vector<Ty> r;
    if (f.env) for (auto id : *f.env) r.push_back(f.locals[id].ty);
    return r;
}

// i64 minta → érték (`name` = új regiszter)
string from_bits_g(const string& name, const string& raw, const Ty& t) {
    switch (t.k) {
        case TyK::Int: case TyK::Fixed: return cat("  ", name, " = add i64 ", raw, ", 0\n");
        case TyK::Float: return cat("  ", name, " = bitcast i64 ", raw, " to double\n");
        // rekordmezőként: az alsó 4 bájton float
        case TyK::F32: return cat("  ", name, ".lo = trunc i64 ", raw, " to i32\n  ", name, " = bitcast i32 ", name, ".lo to float\n");
        default: return cat("  ", name, " = trunc i64 ", raw, " to i1\n");
    }
}

string to_bits_g(const string& name, const string& v, const Ty& t) {
    switch (t.k) {
        case TyK::Int: case TyK::Fixed: return cat("  ", name, " = add i64 ", v, ", 0\n");
        case TyK::Float: return cat("  ", name, " = bitcast double ", v, " to i64\n");
        default: return cat("  ", name, " = zext i1 ", v, " to i64\n");
    }
}

// Egy elem betöltése a GPU-pufferből: az f32 4 bájtos float-ként áll benne, a többi 8 bájtos mintaként.
string elem_be(const string& name, const string& buf, const string& idx, const Ty& t, size_t mezoszam) {
    if (mezoszam > 0)
        return cat("  ", name, ".i = mul i64 ", idx, ", ", mezoszam, "\n  ", name, " = getelementptr inbounds i64, ptr addrspace(1) ", buf, ", i64 ", name, ".i\n");
    if (t.k == TyK::F32)
        return cat("  ", name, ".p = getelementptr inbounds float, ptr addrspace(1) ", buf, ", i64 ", idx, "\n  ", name, " = load float, ptr addrspace(1) ", name, ".p\n");
    string s = cat("  ", name, ".p = getelementptr inbounds i64, ptr addrspace(1) ", buf, ", i64 ", idx, "\n  ", name, ".raw = load i64, ptr addrspace(1) ", name, ".p\n");
    s += from_bits_g(name, name + ".raw", t);
    return s;
}

string elem_ki(const string& v, const string& buf, const string& idx, const Ty& t, const string& nev) {
    if (t.k == TyK::F32)
        return cat("  ", nev, ".q = getelementptr inbounds float, ptr addrspace(1) ", buf, ", i64 ", idx, "\n  store float ", v, ", ptr addrspace(1) ", nev, ".q\n");
    string s = to_bits_g(nev + ".b", v, t);
    s += cat("  ", nev, ".q = getelementptr inbounds i64, ptr addrspace(1) ", buf, ", i64 ", idx, "\n  store i64 ", nev, ".b, ptr addrspace(1) ", nev, ".q\n");
    return s;
}

// A kernel hibaága: az első hibázó munkaelem a hibarekeszét a közös pufferbe másolja.
const char* HIBA_MASOL = R"(herr:
  %hz = cmpxchg ptr addrspace(1) %hiba, i32 0, i32 1 syncscope("device") monotonic monotonic
  %hnyert = extractvalue { i32, i1 } %hz, 1
  br i1 %hnyert, label %hmasol, label %end
hmasol:
  %hp1 = getelementptr inbounds i64, ptr %h, i64 1
  %hq1 = getelementptr inbounds i64, ptr addrspace(1) %hiba, i64 1
  %hv1 = load i64, ptr %hp1
  store i64 %hv1, ptr addrspace(1) %hq1
  %hp2 = getelementptr inbounds i64, ptr %h, i64 2
  %hq2 = getelementptr inbounds i64, ptr addrspace(1) %hiba, i64 2
  %hv2 = load i64, ptr %hp2
  store i64 %hv2, ptr addrspace(1) %hq2
  %hp3 = getelementptr inbounds i64, ptr %h, i64 3
  %hq3 = getelementptr inbounds i64, ptr addrspace(1) %hiba, i64 3
  %hv3 = load i64, ptr %hp3
  store i64 %hv3, ptr addrspace(1) %hq3
  %hp4 = getelementptr inbounds i64, ptr %h, i64 4
  %hq4 = getelementptr inbounds i64, ptr addrspace(1) %hiba, i64 4
  %hv4 = load i64, ptr %hp4
  store i64 %hv4, ptr addrspace(1) %hq4
  %hp5 = getelementptr inbounds i64, ptr %h, i64 5
  %hq5 = getelementptr inbounds i64, ptr addrspace(1) %hiba, i64 5
  %hv5 = load i64, ptr %hp5
  store i64 %hv5, ptr addrspace(1) %hq5
  br label %end
)";

string join(const vector<string>& v, const string& sep) {
    string r;
    for (size_t i = 0; i < v.size(); i++) { if (i) r += sep; r += v[i]; }
    return r;
}

string kernel(const TProgram& p, size_t index, const Site& site) {
    const TFunction& f = find_fn(p, site.func);
    vector<Ty> caps = captures(f);
    vector<string> params{"ptr addrspace(1) %be", "ptr addrspace(1) %ki", "i64 %n", "ptr addrspace(1) %hiba"};
    if (site.op == GpuOp::Reduce) params.push_back("i64 %chunk");
    // az elkapott értékek kernelparaméterként jönnek (a bool i64-ként)
    string pre;
    vector<string> cap_args;
    for (size_t k = 0; k < caps.size(); k++) {
        switch (caps[k].k) {
            case TyK::Float: params.push_back(cat("double %c", k)); cap_args.push_back(cat("double %c", k)); break;
            case TyK::F32: params.push_back(cat("float %c", k)); cap_args.push_back(cat("float %c", k)); break;
            case TyK::Int: case TyK::Fixed: params.push_back(cat("i64 %c", k)); cap_args.push_back(cat("i64 %c", k)); break;
            default:
                params.push_back(cat("i64 %cw", k));
                pre += cat("  %c", k, " = trunc i64 %cw", k, " to i1\n");
                cap_args.push_back(cat("i1 %c", k));
        }
    }
    string callee = gpu_symbol(site.func);
    const Ty& t = site.elem;
    string b;
    // a második bemenet a kernel 5. paramétere (az elkapott értékek előtt)
    if (site.op == GpuOp::Zip) params.insert(params.begin() + 4, "ptr addrspace(1) %be2");
    b += cat("define spir_kernel void @", gpu_kernel_name(index), "(", join(params, ", "), ") {\nentry:\n");
    b += pre;
    // a munkaelem hibarekesze (a hívott függvények rejtett első paramétere)
    b += "  %h = alloca [6 x i64]\n  store i64 0, ptr %h\n";
    cap_args.insert(cap_args.begin(), "ptr %h");
    size_t n1 = mezok(p, site.elem).size();
    size_t n2 = mezok(p, site.elem2).size();
    if (site.op == GpuOp::Map || site.op == GpuOp::Zip) {
        const Ty& u = site.out;
        b += "  %i = call spir_func i64 @_Z13get_global_idj(i32 0)\n";
        b += "  %ok = icmp slt i64 %i, %n\n  br i1 %ok, label %body, label %end\nbody:\n";
        b += elem_be("%x", "%be", "%i", t, n1);
        vector<string> args = cap_args;
        args.push_back(ll(t) + " %x");
        if (site.op == GpuOp::Zip) {
            b += elem_be("%y", "%be2", "%i", site.elem2, n2);
            args.push_back(ll(site.elem2) + " %y");
        }
        b += cat("  %r = call spir_func ", ll(u), " ", callee, "(", join(args, ", "), ")\n");
        b += "  %hv = load i64, ptr %h\n  %hb = icmp ne i64 %hv, 0\n  br i1 %hb, label %herr, label %store\nstore:\n";
        b += elem_ki("%r", "%ki", "%i", u, "%o");
        b += "  br label %end\n";
        b += HIBA_MASOL;
        b += "end:\n  ret void\n}\n";
    } else {
        string tl = ll(t);
        b += cat("  %acc = alloca ", tl, "\n  %j = alloca i64\n");
        b += "  %id = call spir_func i64 @_Z13get_global_idj(i32 0)\n";
        b += "  %start = mul i64 %id, %chunk\n";
        b += "  %ok = icmp slt i64 %start, %n\n  br i1 %ok, label %body, label %end\nbody:\n";
        b += "  %e0 = add i64 %start, %chunk\n  %lt = icmp slt i64 %e0, %n\n";
        b += "  %stop = select i1 %lt, i64 %e0, i64 %n\n";
        b += elem_be("%x0", "%be", "%start", t, 0);
        b += cat("  store ", tl, " %x0, ptr %acc\n");
        b += "  %s1 = add i64 %start, 1\n  store i64 %s1, ptr %j\n  br label %cond\ncond:\n";
        b += "  %jv = load i64, ptr %j\n  %more = icmp slt i64 %jv, %stop\n";
        b += "  br i1 %more, label %loop, label %done\nloop:\n";
        b += cat("  %a = load ", tl, ", ptr %acc\n");
        b += elem_be("%xj", "%be", "%jv", t, 0);
        vector<string> args = cap_args;
        args.push_back(tl + " %a");
        args.push_back(tl + " %xj");
        b += cat("  %r = call spir_func ", tl, " ", callee, "(", join(args, ", "), ")\n");
        b += "  %hv = load i64, ptr %h\n  %hb = icmp ne i64 %hv, 0\n  br i1 %hb, label %herr, label %next\nnext:\n";
        b += cat("  store ", tl, " %r, ptr %acc\n");
        b += "  %jn = add i64 %jv, 1\n  store i64 %jn, ptr %j\n  br label %cond\ndone:\n";
        b += cat("  %res = load ", tl, ", ptr %acc\n");
        b += elem_ki("%res", "%ki", "%id", t, "%o");
        b += "  br label %end\n";
        b += HIBA_MASOL;
        b += "end:\n  ret void\n}\n";
    }
    return b;
}

string hex_d(double x) { return float_literal(x); }
string hex_f(double x) { return float_literal((double)(float)x); }

// Egy Aurela-függvény GPU-változata (`spir_func`), a számokra korlátozott részhalmazban.
struct FnEmit {
    const TProgram& p;
    const TFunction& f;
    std::set<string>& builtins;
    string body;
    vector<string> slots;
    size_t tmp = 0, label = 0;
    string current = "entry";
    bool terminated = false;
    vector<std::pair<string, string>> loops;
    bool hiba_ag = false;
    size_t sor = 0;

    FnEmit(const TProgram& p_, const TFunction& f_, std::set<string>& b) : p(p_), f(f_), builtins(b) {}

    string t() { tmp++; return "%t" + std::to_string(tmp); }
    string lab(const string& base) { label++; return base + "." + std::to_string(label); }
    void line(const string& s) { body += "  "; body += s; body += '\n'; }
    string val(const string& instr) { string x = t(); line(x + " = " + instr); return x; }
    void term(const string& s) { line(s); terminated = true; }
    void block_start(const string& l) { body += l; body += ":\n"; current = l; terminated = false; }

    string emit() {
        string allocas;
        slots.clear();
        for (size_t i = 0; i < f.locals.size(); i++) slots.push_back(cat("%v", i));
        for (size_t i = 0; i < f.locals.size(); i++) allocas += cat("  %v", i, " = alloca ", ll(f.locals[i].ty), "\n");
        // paraméterek: az elkapott változók, majd a függvény paraméterei
        vector<LocalId> ids;
        if (f.env) ids = *f.env;
        ids.insert(ids.end(), f.params.begin(), f.params.end());
        vector<string> params{"ptr %h"};
        for (auto id : ids) {
            string ty = ll(f.locals[id].ty);
            params.push_back(cat(ty, " %a", id));
            allocas += cat("  store ", ty, " %a", id, ", ptr %v", id, "\n");
        }
        for (auto& s : f.body) stmt(s);
        if (!terminated) {
            if (f.ret.k == TyK::Void) term("ret void");
            else term("unreachable");
        }
        if (hiba_ag) body += cat("hiba.ki:\n  ", visszaad_nulla(), "\n");
        return cat("define internal spir_func ", ll(f.ret), " ", gpu_symbol(f.symbol), "(", join(params, ", "), ") {\nentry:\n", allocas, body, "}\n");
    }

    // Visszatérés a függvény típusának nullaértékével (a hibaág használja).
    string visszaad_nulla() {
        switch (f.ret.k) {
            case TyK::Void: return "ret void";
            case TyK::Float: return "ret double 0.0";
            case TyK::F32: return "ret float 0.0";
            case TyK::Bool: return "ret i1 false";
            case TyK::Record: return "ret ptr addrspace(1) null";
            default: return "ret i64 0";
        }
    }

    // Ha `feltetel` igaz: a hiba a munkaelem hibarekeszébe kerül, és a függvény visszatér.
    void hiba(const string& feltetel, int64_t fajta, size_t sor_, const string& a0, const string& a1, const string& a2) {
        string hl = lab("hiba");
        string ok = lab("ok");
        term(cat("br i1 ", feltetel, ", label %", hl, ", label %", ok));
        block_start(hl);
        string ertekek[5] = {std::to_string(fajta), std::to_string(sor_), a0, a1, a2};
        for (size_t k = 0; k < 5; k++) {
            string q = val(cat("getelementptr inbounds i64, ptr %h, i64 ", k + 1));
            line(cat("store i64 ", ertekek[k], ", ptr ", q));
        }
        line("store i64 1, ptr %h");
        term("br label %hiba.ki");
        hiba_ag = true;
        block_start(ok);
    }

    // Hívás után: ha a hívott függvény hibát jelzett, ez is visszatér.
    void hiba_utan_hivas() {
        string v = val("load i64, ptr %h");
        string b = val(cat("icmp ne i64 ", v, ", 0"));
        string ok = lab("hivas.ok");
        term(cat("br i1 ", b, ", label %hiba.ki, label %", ok));
        hiba_ag = true;
        block_start(ok);
    }

    string fix_binary(BinOp op, FixInt fx, const string& a, const string& b, size_t sor_) {
        string kod = std::to_string(fx.kod());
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
        bool u64_ = !fx.is_signed && fx.bits == 64;
        int64_t mn = (int64_t)fx.min(), mx = (int64_t)fx.max();
        switch (op) {
            case BinOp::Add: case BinOp::Sub: case BinOp::Mul: {
                const char* instr = op == BinOp::Add ? "add" : op == BinOp::Sub ? "sub" : "mul";
                string r = val(cat(instr, " i64 ", a, ", ", b));
                string rossz;
                if (u64_) {
                    if (op == BinOp::Add) rossz = val(cat("icmp ult i64 ", r, ", ", a));
                    else if (op == BinOp::Sub) rossz = val(cat("icmp ult i64 ", a, ", ", b));
                    else {
                        string nz = val(cat("icmp ne i64 ", a, ", 0"));
                        string oszto = val(cat("select i1 ", nz, ", i64 ", a, ", i64 1"));
                        string q = val(cat("udiv i64 ", r, ", ", oszto));
                        string mas = val(cat("icmp ne i64 ", q, ", ", b));
                        rossz = val(cat("and i1 ", nz, ", ", mas));
                    }
                } else if (!fx.is_signed && op != BinOp::Sub) {
                    // két nemnegatív, legfeljebb 32 bites szám összege / szorzata előjel nélkül pontos
                    rossz = val(cat("icmp ugt i64 ", r, ", ", mx));
                } else {
                    string kicsi = val(cat("icmp slt i64 ", r, ", ", mn));
                    string nagy = val(cat("icmp sgt i64 ", r, ", ", mx));
                    rossz = val(cat("or i1 ", kicsi, ", ", nagy));
                }
                hiba(rossz, H_TULCSORDULAS, sor_, kod, "0", "0");
                return r;
            }
            case BinOp::WrapAdd: case BinOp::WrapSub: case BinOp::WrapMul: {
                const char* instr = op == BinOp::WrapAdd ? "add" : op == BinOp::WrapSub ? "sub" : "mul";
                string r = val(cat(instr, " i64 ", a, ", ", b));
                if (fx.bits == 64) return r;
                string sz = val(cat("trunc i64 ", r, " to i", fx.bits));
                return val(cat(fx.is_signed ? "sext" : "zext", " i", fx.bits, " ", sz, " to i64"));
            }
            case BinOp::Div: case BinOp::Mod: {
                string nulla = val(cat("icmp eq i64 ", b, ", 0"));
                hiba(nulla, H_OSZTAS_NULLA, sor_, "0", "0", "0");
                const char* instr = op == BinOp::Div ? (u64_ ? "udiv" : "sdiv") : (u64_ ? "urem" : "srem");
                string r = val(cat(instr, " i64 ", a, ", ", b));
                if (fx.is_signed && op == BinOp::Div) {
                    // MIN / -1 = MAX + 1 (64 biten még pontos)
                    string nagy = val(cat("icmp sgt i64 ", r, ", ", mx));
                    hiba(nagy, H_TULCSORDULAS, sor_, kod, "0", "0");
                }
                return r;
            }
            default: abort();
        }
    }

    // Átváltás számtípusok között, a céltípus tartományának ellenőrzésével (mint a CPU-n).
    string atvalt(const string& v, const Ty& honnan, const Ty& hova, size_t sor_) {
        auto egesz = [](const Ty& x) { return x.k == TyK::Int || x.k == TyK::Fixed; };
        auto u64_ = [](const Ty& x) { return x.k == TyK::Fixed && !x.fix.is_signed && x.fix.bits == 64; };
        auto elojeles = [](const Ty& x) { return x.k == TyK::Int || (x.k == TyK::Fixed && x.fix.is_signed); };
        string cel_kod = std::to_string(hova.k == TyK::Fixed ? hova.fix.kod() : 0);
        if (egesz(honnan) && egesz(hova)) {
            string jelzo = std::to_string((int64_t)u64_(honnan));
            optional<string> rossz;
            if (hova.k == TyK::Int) {
                if (u64_(honnan)) rossz = val(cat("icmp slt i64 ", v, ", 0"));
            } else if (hova.fix.bits == 64) {
                if (elojeles(honnan)) rossz = val(cat("icmp slt i64 ", v, ", 0"));
            } else {
                int64_t mn = (int64_t)hova.fix.min(), mx = (int64_t)hova.fix.max();
                if (u64_(honnan)) rossz = val(cat("icmp ugt i64 ", v, ", ", mx));
                else {
                    string kicsi = val(cat("icmp slt i64 ", v, ", ", mn));
                    string nagy = val(cat("icmp sgt i64 ", v, ", ", mx));
                    rossz = val(cat("or i1 ", kicsi, ", ", nagy));
                }
            }
            if (rossz) hiba(*rossz, H_ATVALT, sor_, v, jelzo, cel_kod);
            return v;
        }
        if ((honnan.k == TyK::Float || honnan.k == TyK::F32) && egesz(hova)) {
            // nulla felé csonkít; NaN és tartományon kívül: hiba
            bool f32_ = honnan.k == TyK::F32;
            const char* ft = f32_ ? "float" : "double";
            const char* also_op;
            double also, felso;
            if (hova.k == TyK::Int) { also_op = "oge"; also = -9223372036854775808.0; felso = 9223372036854775808.0; }
            else {
                also = (double)(hova.fix.min() - 1);
                // f32-ben a MIN - 1 nem mindig ábrázolható: ott a MIN-től felfelé
                if (f32_ && (double)(float)also != also) { also_op = "oge"; also = (double)hova.fix.min(); felso = (double)(hova.fix.max() + 1); }
                else { also_op = "ogt"; felso = (double)(hova.fix.max() + 1); }
            }
            auto hex = [&](double x) { return f32_ ? hex_f(x) : hex_d(x); };
            string a = val(cat("fcmp ", also_op, " ", ft, " ", v, ", ", hex(also)));
            string fe = val(cat("fcmp olt ", ft, " ", v, ", ", hex(felso)));
            string jo = val(cat("and i1 ", a, ", ", fe));
            string rossz = val(cat("xor i1 ", jo, ", true"));
            int64_t fajta;
            string minta;
            if (f32_) {
                string b32 = val(cat("bitcast float ", v, " to i32"));
                fajta = H_ATVALT_F32;
                minta = val(cat("zext i32 ", b32, " to i64"));
            } else {
                fajta = H_ATVALT_FLOAT;
                minta = val(cat("bitcast double ", v, " to i64"));
            }
            hiba(rossz, fajta, sor_, minta, cel_kod, "0");
            const char* instr = u64_(hova) ? "fptoui" : "fptosi";
            return val(cat(instr, " ", ft, " ", v, " to i64"));
        }
        if (egesz(honnan)) {
            const char* instr = u64_(honnan) ? "uitofp" : "sitofp";
            return val(cat(instr, " i64 ", v, " to ", ll(hova)));
        }
        if (honnan.k == TyK::Float && hova.k == TyK::F32) return val(cat("fptrunc double ", v, " to float"));
        if (honnan.k == TyK::F32 && hova.k == TyK::Float) return val(cat("fpext float ", v, " to double"));
        return v;
    }

    void block(const vector<TStmt>& ss) { for (auto& s : ss) stmt(s); }

    void stmt(const TStmt& s) {
        if (s.kind == TSK::Sor) { sor = s.line; return; }
        if (terminated) { string l = lab("dead"); block_start(l); }
        switch (s.kind) {
            case TSK::Sor: break;
            case TSK::Atiranyit: fprintf(stderr, "átirányítás a GPU-n\n"); abort();
            case TSK::Store: {
                string x = expr(*s.e);
                string slot = slots[s.place->root.id];
                line(cat("store ", ll(s.e->ty), " ", x, ", ptr ", slot));
                break;
            }
            case TSK::Expr: expr(*s.e); break;
            case TSK::Return:
                if (!s.has_e) term("ret void");
                else { string x = expr(*s.e); term(cat("ret ", ll(s.e->ty), " ", x)); }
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

    string binary(BinOp op, const Ty& ty, const string& a, const string& b) {
        auto ipred = [](BinOp o) -> const char* {
            switch (o) {
                case BinOp::Eq: return "eq"; case BinOp::Ne: return "ne"; case BinOp::Lt: return "slt";
                case BinOp::Le: return "sle"; case BinOp::Gt: return "sgt"; case BinOp::Ge: return "sge";
                default: abort();
            }
        };
        if (ty.k == TyK::Int) {
            const char* instr;
            switch (op) {
                case BinOp::Add: case BinOp::WrapAdd: instr = "add"; break;
                case BinOp::Sub: case BinOp::WrapSub: instr = "sub"; break;
                case BinOp::Mul: case BinOp::WrapMul: instr = "mul"; break;
                case BinOp::Div: instr = "sdiv"; break;
                case BinOp::Mod: instr = "srem"; break;
                default: return val(cat("icmp ", ipred(op), " i64 ", a, ", ", b));
            }
            return val(cat(instr, " i64 ", a, ", ", b));
        }
        if (ty.k == TyK::Float || ty.k == TyK::F32) {
            const char* ft = ty.k == TyK::F32 ? "float" : "double";
            const char* instr;
            switch (op) {
                case BinOp::Add: instr = "fadd"; break;
                case BinOp::Sub: instr = "fsub"; break;
                case BinOp::Mul: instr = "fmul"; break;
                case BinOp::Div: instr = "fdiv"; break;
                case BinOp::Mod: instr = "frem"; break;
                default: {
                    const char* pred;
                    switch (op) {
                        case BinOp::Eq: pred = "oeq"; break; case BinOp::Ne: pred = "une"; break;
                        case BinOp::Lt: pred = "olt"; break; case BinOp::Le: pred = "ole"; break;
                        case BinOp::Gt: pred = "ogt"; break; case BinOp::Ge: pred = "oge"; break;
                        default: abort();
                    }
                    return val(cat("fcmp ", pred, " ", ft, " ", a, ", ", b));
                }
            }
            return val(cat(instr, " ", ft, " ", a, ", ", b));
        }
        return val(cat("icmp ", ipred(op), " i1 ", a, ", ", b));
    }

    string expr(const TExpr& e) {
        switch (e.kind) {
            case XK::Int: return std::to_string(e.i);
            case XK::Float:
                if (e.ty.k == TyK::F32) return hex_f(e.f);
                return hex_d(e.f);
            case XK::Bool: return e.b ? "true" : "false";
            case XK::Static: {
                const ConstVal& c = *e.cv;
                switch (c.k) {
                    case CVK::Int: case CVK::Fixed: return std::to_string(c.i);
                    case CVK::Bool: return c.b ? "true" : "false";
                    case CVK::Float: return hex_d(c.f);
                    case CVK::F32: return hex_f(c.f);
                    default: fprintf(stderr, "a képesség-ellenőrző kiszűri\n"); abort();
                }
            }
            case XK::Field: {
                string pp = expr(*e.x);
                Ty mt = mezok(p, e.x->ty)[e.id];
                string q = val(cat("getelementptr inbounds i64, ptr addrspace(1) ", pp, ", i64 ", e.id));
                string raw = val(cat("load i64, ptr addrspace(1) ", q));
                string n = t();
                body += from_bits_g(n, raw, mt);
                return n;
            }
            case XK::Local: return val(cat("load ", ll(e.ty), ", ptr ", slots[e.id]));
            case XK::Unary: {
                string v = expr(*e.x);
                if (e.unop == UnOp::Neg) {
                    if (e.x->ty.k == TyK::Float) return val(cat("fneg double ", v));
                    if (e.x->ty.k == TyK::F32) return val(cat("fneg float ", v));
                    if (e.x->ty.k == TyK::Fixed) {
                        // csak előjeles típus negálható; -MIN nem fér el
                        FixInt fx = e.x->ty.fix;
                        string r = val(cat("sub i64 0, ", v));
                        string nagy = val(cat("icmp sgt i64 ", r, ", ", fx.max()));
                        hiba(nagy, H_TULCSORDULAS, sor, std::to_string(fx.kod()), "0", "0");
                        return r;
                    }
                    return val(cat("sub i64 0, ", v));
                }
                return val(cat("xor i1 ", v, ", true"));
            }
            case XK::Binary: {
                if (e.binop == BinOp::And || e.binop == BinOp::Or) {
                    // rövidzár: a jobb oldal csak szükség esetén értékelődik ki (pl. osztás nullával)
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
                const TExpr& l = *e.x;
                string a = expr(l);
                string b = expr(*e.y);
                if (l.ty.k == TyK::Fixed) return fix_binary(e.binop, l.ty.fix, a, b, e.line);
                if (l.ty.k == TyK::Int && (e.binop == BinOp::Div || e.binop == BinOp::Mod)) {
                    // mint a CPU-n: nulla osztó és MIN / -1 futásidejű hiba
                    string nulla = val(cat("icmp eq i64 ", b, ", 0"));
                    hiba(nulla, H_OSZTAS_NULLA, e.line, "0", "0", "0");
                    string m1 = val(cat("icmp eq i64 ", b, ", -1"));
                    string mn = val(cat("icmp eq i64 ", a, ", ", INT64_MIN));
                    string tul = val(cat("and i1 ", m1, ", ", mn));
                    hiba(tul, H_OSZTAS_TUL, e.line, "0", "0", "0");
                }
                return binary(e.binop, l.ty, a, b);
            }
            case XK::Atvalt: {
                string v = expr(*e.x);
                return atvalt(v, e.x->ty, e.ty, e.line);
            }
            case XK::Cast: {
                string v = expr(*e.x);
                const Ty& from = e.x->ty;
                if (from.k == TyK::Float && e.ty.k == TyK::Int) return val(cat("fptosi double ", v, " to i64"));
                if (from.k == TyK::Int && e.ty.k == TyK::Float) return val(cat("sitofp i64 ", v, " to double"));
                if (from.k == TyK::Bool && e.ty.k == TyK::Int) return val(cat("zext i1 ", v, " to i64"));
                abort();
            }
            case XK::Call: {
                vector<string> list{"ptr %h"};
                for (auto& a : e.args) { string v = expr(a); list.push_back(ll(a.ty) + " " + v); }
                string call = cat("call spir_func ", ll(e.ty), " ", gpu_symbol(e.s), "(", join(list, ", "), ")");
                string r;
                if (e.ty.k == TyK::Void) line(call);
                else r = val(call);
                hiba_utan_hivas();
                return r;
            }
            case XK::RtCall: {
                vector<string> vals;
                for (auto& a : e.args) vals.push_back(expr(a));
                return math(e.s, vals);
            }
            case XK::Bit: {
                vector<string> vals;
                for (auto& a : e.args) vals.push_back(expr(a));
                if (e.bitop == BitOp::Szamol) builtins.insert(CTPOP_DECL);
                string out;
                size_t n = tmp;
                string result = bitop_emit(e.bitop, vals, [&]() { n++; return "%t" + std::to_string(n); }, out);
                tmp = n;
                body += out;
                return result;
            }
            default: fprintf(stderr, "az ellenőrzés kiszűri\n"); abort();
        }
    }

    // `math` függvények: OpenCL beépített függvények (Itanium-névkódolással), az egészekre select.
    string math(const string& func, const vector<string>& v) {
        static const std::map<string, string> unary = {
            {"math_gyok", "_Z4sqrtd"}, {"math_sin", "_Z3sind"}, {"math_cos", "_Z3cosd"}, {"math_tan", "_Z3tand"},
            {"math_ln", "_Z3logd"}, {"math_exp", "_Z3expd"}, {"math_lefele", "_Z5floord"}, {"math_felfele", "_Z4ceild"},
            {"math_kerekit", "_Z5roundd"}, {"math_abs_float", "_Z4fabsd"}};
        static const std::map<string, string> binary_f = {
            {"math_hatvany", "_Z3powdd"}, {"math_min_float", "_Z4fmindd"}, {"math_max_float", "_Z4fmaxdd"}};
        auto u = unary.find(func);
        if (u != unary.end()) {
            builtins.insert(cat("declare spir_func double @", u->second, "(double)"));
            return val(cat("call spir_func double @", u->second, "(double ", v[0], ")"));
        }
        auto bf = binary_f.find(func);
        if (bf != binary_f.end()) {
            builtins.insert(cat("declare spir_func double @", bf->second, "(double, double)"));
            return val(cat("call spir_func double @", bf->second, "(double ", v[0], ", double ", v[1], ")"));
        }
        if (func == "math_abs_int") {
            string neg = val(cat("icmp slt i64 ", v[0], ", 0"));
            string m = val(cat("sub i64 0, ", v[0]));
            return val(cat("select i1 ", neg, ", i64 ", m, ", i64 ", v[0]));
        }
        if (func == "math_min_int" || func == "math_max_int") {
            const char* pred = func == "math_min_int" ? "slt" : "sgt";
            string c = val(cat("icmp ", pred, " i64 ", v[0], ", ", v[1]));
            return val(cat("select i1 ", c, ", i64 ", v[0], ", i64 ", v[1]));
        }
        fprintf(stderr, "nem GPU-s math függvény: %s\n", func.c_str());
        abort();
    }
};

}  // namespace

string gpu_kernel_name(size_t index) { return "aur_k" + std::to_string(index); }

GpuOutput gpu_emit(const TProgram& p, const vector<Site>& sites) {
    string out;
    out += "; Aurela GPU-kernelek (SPIR-V / OpenCL)\n";
    out += "target triple = \"spirv64-unknown-unknown\"\n\n";
    out += "declare spir_func i64 @_Z13get_global_idj(i32)\n";

    std::set<string> builtins;
    std::set<string> emitted;
    string functions, kernels;
    vector<bool> uses_f64;

    for (size_t i = 0; i < sites.size(); i++) {
        auto& site = sites[i];
        // a kernel által elérhető függvények (a meghívottakkal együtt)
        vector<string> work{site.func};
        vector<string> reach;
        std::set<string> seen;
        while (!work.empty()) {
            string sym = work.back();
            work.pop_back();
            if (!seen.insert(sym).second) continue;
            const TFunction& f = find_fn(p, sym);
            for (auto& s : f.body)
                visit_stmt(s, [&](const TExpr& e) { if (e.kind == XK::Call) work.push_back(e.s); });
            reach.push_back(sym);
        }
        auto fl = [&](const Ty& t) {
            if (t.k == TyK::Float) return true;
            for (auto& m : mezok(p, t)) if (m.k == TyK::Float) return true;
            return false;
        };
        bool f64 = fl(site.elem) || fl(site.elem2) || site.out.k == TyK::Float;
        if (!f64)
            for (auto& s : reach) {
                const TFunction& f = find_fn(p, s);
                if (f.ret.k == TyK::Float) { f64 = true; break; }
                for (auto& l : f.locals) if (fl(l.ty)) { f64 = true; break; }
                if (f64) break;
            }
        uses_f64.push_back(f64);
        for (auto& sym : reach) {
            if (emitted.insert(sym).second) {
                FnEmit fe(p, find_fn(p, sym), builtins);
                functions += fe.emit();
                functions += '\n';
            }
        }
        kernels += kernel(p, i, site);
        kernels += '\n';
    }
    for (auto& b : builtins) { out += b; out += '\n'; }
    out += '\n';
    out += functions;
    out += kernels;
    return GpuOutput{std::move(out), std::move(uses_f64)};
}
