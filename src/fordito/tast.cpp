#include "tast.hpp"
#include <cctype>

const char* bpf_korny_nev(BpfKorny k) {
    switch (k) {
        case BpfKorny::Xdp: return "bpf.Xdp";
        case BpfKorny::Tracepoint: return "bpf.Tracepoint";
        case BpfKorny::Lsm: return "bpf.Lsm";
        case BpfKorny::Utemezo: return "bpf.Utemezo";
    }
    return "?";
}

std::optional<FixInt> FixInt::from_name(const std::string& s) {
    if (s.empty()) return std::nullopt;
    bool sg = s[0] == 'i';
    if (!sg && s[0] != 'u') return std::nullopt;
    std::string d = s.substr(1);
    if (!d.empty() && d[0] == '+') d = d.substr(1);
    if (d.empty() || d.size() > 9) return std::nullopt;
    uint32_t bits = 0;
    for (char c : d) { if (!isdigit((unsigned char)c)) return std::nullopt; bits = bits * 10 + (c - '0'); }
    bool ok = sg ? (bits == 8 || bits == 16 || bits == 32) : (bits == 8 || bits == 16 || bits == 32 || bits == 64);
    if (!ok) return std::nullopt;
    return FixInt{bits, sg};
}

bool Ty::operator==(const Ty& o) const {
    if (k != o.k) return false;
    switch (k) {
        case TyK::Fixed: return fix == o.fix;
        case TyK::Enum: case TyK::Record: case TyK::BpfGyuru: return id == o.id && name_ == o.name_;
        case TyK::Tuple: case TyK::List: case TyK::Task: case TyK::Csatorna: case TyK::Map: case TyK::Fallible: return a == o.a;
        case TyK::Fn: return a == o.a && *r == *o.r;
        case TyK::BpfKorny: return korny == o.korny;
        default: return true;
    }
}

std::string Ty::name() const {
    auto join = [](const std::vector<Ty>& v) {
        std::string s;
        for (size_t i = 0; i < v.size(); i++) s += (i ? ", " : "") + v[i].name();
        return s;
    };
    switch (k) {
        case TyK::Int: return "int";
        case TyK::Float: return "float";
        case TyK::Fixed: return fix.name();
        case TyK::F32: return "f32";
        case TyK::Bajtok: return "bajtok";
        case TyK::Mutato: return "mutato";
        case TyK::Enum: return name_;
        case TyK::Tuple: return "(" + join(a) + ")";
        case TyK::Bool: return "bool";
        case TyK::Str: return "string";
        case TyK::Atom: return "atom";
        case TyK::Void: return "semmi";
        case TyK::Record: return name_;
        case TyK::List: return "[" + a[0].name() + "]";
        case TyK::Fn:
            if (r->k == TyK::Void) return "fn(" + join(a) + ")";
            return "fn(" + join(a) + ") -> " + r->name();
        case TyK::Task: return a[0].k == TyK::Void ? "Task" : "Task[" + a[0].name() + "]";
        case TyK::Fallible: {
            std::string hiba = a[1].k == TyK::Str ? "" : a[1].name();
            return a[0].k == TyK::Void ? "!" + hiba : a[0].name() + "!" + hiba;
        }
        case TyK::Map: return "{" + a[0].name() + ": " + a[1].name() + "}";
        case TyK::BpfKorny: return bpf_korny_nev(korny);
        case TyK::BpfUt: return "bpf.Ut";
        case TyK::BpfGyuru: return "bpf.Gyuru[" + name_ + "]";
        case TyK::Csatorna: return "Csatorna[" + a[0].name() + "]";
        case TyK::Unknown: return "?";
    }
    return "?";
}

std::optional<Ty> Ty::from_name(const std::string& n) {
    if (n == "int") return Ty::Int();
    if (n == "float") return Ty::Float();
    if (n == "bool") return Ty::Bool();
    if (n == "string") return Ty::Str();
    if (n == "f32") return Ty::F32();
    if (auto f = FixInt::from_name(n)) return Ty::Fixed(*f);
    return std::nullopt;
}

int64_t Ty::fajta() const {
    switch (k) {
        case TyK::Int: case TyK::Mutato: return 0;
        case TyK::Fixed: return (!fix.is_signed && fix.bits == 64) ? 5 : 0;
        case TyK::Float: return 1;
        case TyK::F32: return 4;
        case TyK::Bool: return 2;
        default: return 3;
    }
}

bool Ty::is_ref() const {
    switch (k) {
        case TyK::Str: case TyK::Atom: case TyK::Record: case TyK::List: case TyK::Fn: case TyK::Task: case TyK::Fallible:
        case TyK::Map: case TyK::Bajtok: case TyK::Enum: case TyK::Tuple: case TyK::Csatorna: return true;
        default: return false;
    }
}

Ty ConstVal::ty() const {
    switch (k) {
        case CVK::Int: return Ty::Int();
        case CVK::Float: return Ty::Float();
        case CVK::Fixed: return Ty::Fixed(fix);
        case CVK::F32: return Ty::F32();
        case CVK::Bool: return Ty::Bool();
        case CVK::Str: return Ty::Str();
        case CVK::Atom: return Ty::Atom();
        case CVK::List: return Ty::List(t1);
        case CVK::EmptyMap: return Ty::Map(t1, t2);
        case CVK::Record: case CVK::Func: return t1;
    }
    return Ty::Int();
}

TExpr ConstVal::to_expr() const {
    TExpr e(XK::Int, ty());
    switch (k) {
        case CVK::Int: case CVK::Fixed: e.kind = XK::Int; e.i = i; break;
        case CVK::Float: case CVK::F32: e.kind = XK::Float; e.f = f; break;
        case CVK::Bool: e.kind = XK::Bool; e.b = b; break;
        case CVK::Str: e.kind = XK::Str; e.s = s; break;
        case CVK::Func: e.kind = XK::FnRef; e.s = s; break;
        default: e.kind = XK::Static; e.cv = Box<ConstVal>(*this); break;
    }
    return e;
}

bool ConstVal::operator==(const ConstVal& o) const {
    return k == o.k && i == o.i && f == o.f && b == o.b && fix == o.fix && s == o.s && t1 == o.t1 && t2 == o.t2 && elems == o.elems;
}

const char* builtin_debug_nev(Builtin b) {
    switch (b) {
        case Builtin::IoSor: return "IoSor"; case Builtin::IdoVar: return "IdoVar"; case Builtin::IdoUtana: return "IdoUtana";
        case Builtin::IdoMost: return "IdoMost"; case Builtin::IdoMind: return "IdoMind"; case Builtin::FajlOlvas: return "FajlOlvas";
        case Builtin::FajlIr: return "FajlIr"; case Builtin::FajlLetezik: return "FajlLetezik";
        case Builtin::FajlOlvasBajtok: return "FajlOlvasBajtok"; case Builtin::FajlIrBajtok: return "FajlIrBajtok";
        case Builtin::IoArgumentumok: return "IoArgumentumok"; case Builtin::IoKilep: return "IoKilep";
        case Builtin::RendszerIndit: return "RendszerIndit"; case Builtin::RendszerFut: return "RendszerFut";
        case Builtin::RendszerLeallit: return "RendszerLeallit"; case Builtin::RendszerFuttat: return "RendszerFuttat";
        case Builtin::RendszerKimenet: return "RendszerKimenet";
    }
    return "?";
}
