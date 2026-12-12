// Típusos AST: a típusellenőrző kimenete, a kódgenerátor bemenete (a Rust `tast.rs` portja).
// A Rust enumok itt címkézett szerkezetek; a `kind` mondja meg, melyik mező érvényes (lásd a megjegyzéseket).
#pragma once
#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <utility>
#include <vector>
#include "ast.hpp"
#include "bitops.hpp"
#include "box.hpp"
#include "error.hpp"

using RecordId = size_t;
using LocalId = size_t;
using GlobalId = size_t;

// Fix szélességű egész típus: u8, u16, u32, u64, i8, i16, i32 (az `int` a 64 bites előjeles).
struct FixInt {
    uint32_t bits = 0;
    bool is_signed = false;

    static std::optional<FixInt> from_name(const std::string& s);
    std::string name() const { return std::string(is_signed ? "i" : "u") + std::to_string(bits); }
    std::string ll() const { return "i" + std::to_string(bits); }  // LLVM-típus (a tárolás mindig i64)
    int64_t kod() const { return (int64_t)bits * 2 + (is_signed ? 1 : 0); }
    __int128 min() const { return is_signed ? -((__int128)1 << (bits - 1)) : 0; }
    __int128 max() const { return is_signed ? ((__int128)1 << (bits - 1)) - 1 : ((__int128)1 << bits) - 1; }
    bool fits(__int128 v) const { return v >= min() && v <= max(); }
    int64_t tarolt(__int128 v) const { return (int64_t)(uint64_t)v; }
    __int128 ertek(int64_t t) const { return (!is_signed && bits == 64) ? (__int128)(uint64_t)t : (__int128)t; }
    bool operator==(const FixInt&) const = default;
};

enum class BpfKorny { Xdp, Tracepoint, Lsm, Utemezo };
const char* bpf_korny_nev(BpfKorny k);

enum class TyK { Int, Float, Fixed, F32, Bajtok, Mutato, Enum, Tuple, Bool, Str, Atom, Void, Record, List, Fn, Task,
                 Fallible, Map, Csatorna, BpfKorny, BpfUt, BpfGyuru, Unknown };

// Típus. Mezők használata: Fixed: fix | Enum, Record, BpfGyuru: id+name | Tuple: a (elemek) | List, Task, Csatorna: a[0]
// | Fn: a (paraméterek) + r (visszatérés) | Fallible: a[0]=érték, a[1]=hiba | Map: a[0]=kulcs, a[1]=érték | BpfKorny: korny
struct Ty {
    TyK k = TyK::Int;
    FixInt fix;
    size_t id = 0;
    std::string name_;
    std::vector<Ty> a;
    Box<Ty> r;
    BpfKorny korny = BpfKorny::Xdp;

    Ty() = default;
    explicit Ty(TyK k_) : k(k_) {}
    static Ty Int() { return Ty(TyK::Int); }
    static Ty Float() { return Ty(TyK::Float); }
    static Ty F32() { return Ty(TyK::F32); }
    static Ty Bool() { return Ty(TyK::Bool); }
    static Ty Str() { return Ty(TyK::Str); }
    static Ty Atom() { return Ty(TyK::Atom); }
    static Ty Void() { return Ty(TyK::Void); }
    static Ty Bajtok() { return Ty(TyK::Bajtok); }
    static Ty Mutato() { return Ty(TyK::Mutato); }
    static Ty Unknown() { return Ty(TyK::Unknown); }
    static Ty BpfUt() { return Ty(TyK::BpfUt); }
    static Ty Fixed(FixInt f) { Ty t(TyK::Fixed); t.fix = f; return t; }
    static Ty Enum(size_t id, std::string n) { Ty t(TyK::Enum); t.id = id; t.name_ = std::move(n); return t; }
    static Ty Record(RecordId id, std::string n) { Ty t(TyK::Record); t.id = id; t.name_ = std::move(n); return t; }
    static Ty BpfGyuru(RecordId id, std::string n) { Ty t(TyK::BpfGyuru); t.id = id; t.name_ = std::move(n); return t; }
    static Ty BpfKornyezet(BpfKorny k) { Ty t(TyK::BpfKorny); t.korny = k; return t; }
    static Ty Tuple(std::vector<Ty> xs) { Ty t(TyK::Tuple); t.a = std::move(xs); return t; }
    static Ty List(Ty e) { Ty t(TyK::List); t.a.push_back(std::move(e)); return t; }
    static Ty Task(Ty e) { Ty t(TyK::Task); t.a.push_back(std::move(e)); return t; }
    static Ty Csatorna(Ty e) { Ty t(TyK::Csatorna); t.a.push_back(std::move(e)); return t; }
    static Ty Fn(std::vector<Ty> ps, Ty ret) { Ty t(TyK::Fn); t.a = std::move(ps); t.r = Box<Ty>(std::move(ret)); return t; }
    static Ty Fallible(Ty v, Ty e) { Ty t(TyK::Fallible); t.a.push_back(std::move(v)); t.a.push_back(std::move(e)); return t; }
    static Ty Map(Ty k_, Ty v) { Ty t(TyK::Map); t.a.push_back(std::move(k_)); t.a.push_back(std::move(v)); return t; }
    // `T!`: érték vagy szöveges hiba
    static Ty hibas(Ty t) { return Fallible(std::move(t), Str()); }

    const Ty& elem() const { return a[0]; }
    const Ty& ret() const { return *r; }

    bool operator==(const Ty& o) const;
    bool operator!=(const Ty& o) const { return !(*this == o); }
    bool is(TyK x) const { return k == x; }

    std::string name() const;
    // Beépített (nem rekord) típusnév feloldása.
    static std::optional<Ty> from_name(const std::string& name);
    // A futtatókörnyezet értékfajtája (K_INT=0, K_FLOAT=1, K_BOOL=2, K_OBJ=3, K_F32=4, K_U64=5).
    int64_t fajta() const;
    // Referenciaszámlált (heapen élő) típus-e.
    bool is_ref() const;
};

// BPF-művelet (csak BPF-kódban)
enum class BpfOpK { Olvas, Hossz, Felulet, Mezo, Pid, Uid, Arg, ScxSorba, Utvonal, UtVegzodik, UtKezdodik, Ido, Cpu, Veletlen };
struct BpfOp {
    BpfOpK k = BpfOpK::Hossz;
    uint32_t n = 0;       // Mezo: bajt | Arg, Utvonal: i
    bool b = false;       // Mezo: elojeles | ScxSorba: helyi
    RecordId rid = 0;     // Olvas
    bool operator==(const BpfOp&) const = default;
};

// Modulszintű szótár, amely BPF-mapként él.
struct BpfMap {
    GlobalId global = 0;
    std::string nev;
    Ty kulcs, ertek;
    uint32_t max = 0;
    std::optional<RecordId> gyuru;
    bool operator==(const BpfMap&) const = default;
};

struct BpfProgram {
    std::string func;
    std::string tipus;  // "xdp" vagy "tracepoint/<kategória>/<név>"
    bool operator==(const BpfProgram&) const = default;
};

struct Local {
    std::string name;
    Ty ty;
    bool operator==(const Local&) const = default;
};

// Fordításkor ismert érték (konstansok és modulváltozók kezdőértéke).
enum class CVK { Int, Float, Fixed, F32, Bool, Str, Atom, List, Record, EmptyMap, Func };
struct TExpr;
struct ConstVal {
    CVK k = CVK::Int;
    int64_t i = 0;          // Int, Fixed (tárolt alak)
    double f = 0;           // Float, F32
    bool b = false;
    FixInt fix;             // Fixed
    std::string s;          // Str, Atom, Func (szimbólum)
    Ty t1, t2;              // List: t1=elemtípus | Record: t1=típus | EmptyMap: t1=kulcs, t2=érték | Func: t1=függvénytípus
    std::vector<ConstVal> elems;  // List, Record

    static ConstVal Int(int64_t v) { ConstVal c; c.k = CVK::Int; c.i = v; return c; }
    static ConstVal Float(double v) { ConstVal c; c.k = CVK::Float; c.f = v; return c; }
    static ConstVal Fixed(int64_t v, FixInt f) { ConstVal c; c.k = CVK::Fixed; c.i = v; c.fix = f; return c; }
    static ConstVal F32(double v) { ConstVal c; c.k = CVK::F32; c.f = v; return c; }
    static ConstVal Bool(bool v) { ConstVal c; c.k = CVK::Bool; c.b = v; return c; }
    static ConstVal Str(std::string v) { ConstVal c; c.k = CVK::Str; c.s = std::move(v); return c; }
    static ConstVal Atom(std::string v) { ConstVal c; c.k = CVK::Atom; c.s = std::move(v); return c; }
    static ConstVal List(Ty e, std::vector<ConstVal> xs) { ConstVal c; c.k = CVK::List; c.t1 = std::move(e); c.elems = std::move(xs); return c; }
    static ConstVal Record(Ty t, std::vector<ConstVal> xs) { ConstVal c; c.k = CVK::Record; c.t1 = std::move(t); c.elems = std::move(xs); return c; }
    static ConstVal EmptyMap(Ty k_, Ty v) { ConstVal c; c.k = CVK::EmptyMap; c.t1 = std::move(k_); c.t2 = std::move(v); return c; }
    static ConstVal Func(std::string sym, Ty t) { ConstVal c; c.k = CVK::Func; c.s = std::move(sym); c.t1 = std::move(t); return c; }

    Ty ty() const;
    TExpr to_expr() const;
    bool operator==(const ConstVal& o) const;
};

// Változó: helyi vagy modulváltozó.
struct Root {
    bool global = false;
    size_t id = 0;
    bool operator==(const Root&) const = default;
};

enum class AccK { Field, Index, MapKey };
struct Access {
    AccK k = AccK::Field;
    size_t idx = 0;       // Field: mező sorszáma | Index, MapKey: a forrássor
    Box<TExpr> e;         // Index, MapKey: index / kulcs kifejezés
};

// Írható hely: változó, és azon belül mező- / listaelem-elérések lánca.
struct TPlace {
    Root root;
    Ty root_ty;
    std::vector<Access> path;
};

enum class Builtin { IoSor, IdoVar, IdoUtana, IdoMost, IdoMind, FajlOlvas, FajlIr, FajlLetezik, FajlOlvasBajtok,
                     FajlIrBajtok, IoArgumentumok, IoKilep, RendszerIndit, RendszerFut, RendszerLeallit,
                     RendszerFuttat, RendszerKimenet };
// A Rust `{:?}` neve (a képesség-ellenőrző ebből képezi a futtatókörnyezeti nevet).
const char* builtin_debug_nev(Builtin b);

enum class GpuOp { Map, Reduce, Zip };
enum class ListMut { Torol, Beszur, MapTorol, BajtIr, BajtPush, BajtPop, BajtHozzafuz };
enum class ListOp { Each, Map, Filter, Reduce, ParMap, ParFilter, ParReduce };
inline bool listop_parhuzamos(ListOp o) { return o == ListOp::ParMap || o == ListOp::ParFilter || o == ListOp::ParReduce; }

struct TStmt;

// `kif else e => kezelo`: tartalékérték (kifejezés) vagy blokk (utolsó sora: last)
struct ElseHandler {
    bool block = false;
    Box<TExpr> expr;
    std::vector<TStmt> stmts;
    Box<TExpr> last;
};

enum class XK { Int, Float, Bool, Str, Static, Local, Global, Unary, Binary, Call, Cast, Atvalt, Print, Record, List,
                Map, MapGet, Field, Index, Len, Push, Pop, FnRef, Closure, CallValue, Spawn, Tuple, KulsoHivas, Await,
                Builtin, RtCall, MakeOk, MakeErr, Try, Else, ListMut, Bit, Bpf, Gpu, ListOp };

// Típusos kifejezés. Mezők használata fajtánként:
//   Int: i | Float: f | Bool: b | Str: s | Static: cv | Local, Global: id | Unary: unop,x
//   Binary: binop,x,y,line | Call: s=függvény, args | Cast: x | Atvalt: x,line | Print: x
//   Record: id,args | List: args | Map: pairs | MapGet: x,y,line | Field: x,id=mező | Index: x,y,line | Len: x
//   Push: place,x | Pop: place,line | FnRef: s | Closure: s=függvény, args=elkapott értékek
//   CallValue: x=hívott, args | Spawn: s,args,vedett,b=halasztott | Tuple: args | KulsoHivas: s=név,args
//   Await: x | Builtin: builtin,args | RtCall: s=függvény,args,bits | MakeOk: x (lehet üres) | MakeErr: x
//   Try: x,b=in_main,line | Else: x,err_local,handler | ListMut: listmut,place,args,line | Bit: bitop,args
//   Bpf: bpfop,args | Gpu: gpuop,x=lista,y=függvény,z=init,site | ListOp: listop,x=lista,y=függvény,z=init,site
struct TExpr {
    XK kind = XK::Int;
    Ty ty;
    int64_t i = 0;
    double f = 0;
    bool b = false;
    std::string s;
    Box<TExpr> x, y, z;
    std::vector<TExpr> args;
    size_t id = 0;
    size_t line = 0;
    UnOp unop = UnOp::Neg;
    BinOp binop = BinOp::Add;
    Builtin builtin = Builtin::IoSor;
    BitOp bitop = BitOp::Es;
    GpuOp gpuop = GpuOp::Map;
    ListOp listop = ListOp::Each;
    ListMut listmut = ListMut::Torol;
    BpfOp bpfop;
    Box<TPlace> place;
    Box<ConstVal> cv;
    std::vector<std::pair<TExpr, TExpr>> pairs;
    std::optional<int64_t> vedett;
    uint32_t bits = 0;
    std::optional<LocalId> err_local;
    ElseHandler handler;
    std::pair<size_t, Pos> site;

    TExpr() = default;
    TExpr(XK k_, Ty t_) : kind(k_), ty(std::move(t_)) {}
};

enum class TSK { Sor, Store, If, While, Break, Continue, Return, Expr, Atiranyit };

struct TBranch;
struct TCel {
    int64_t fd = 1;
    bool hozzafuz = false;
    Box<TExpr> cel;
};

// Típusos utasítás: Sor: line | Store: place,e | If: branches,else_body | While: e=cond,body | Return: e (lehet üres: has_e=false)
// | Expr: e | Atiranyit: celok,inner,line
struct TStmt {
    TSK kind = TSK::Break;
    size_t line = 0;
    Box<TPlace> place;
    Box<TExpr> e;
    bool has_e = false;
    std::vector<std::pair<TExpr, std::vector<TStmt>>> branches;
    std::vector<TStmt> else_body;
    std::vector<TStmt> body;
    std::vector<TCel> celok;
    Box<TStmt> inner;
};

struct TRecord {
    std::string symbol, name;
    std::vector<std::pair<std::string, Ty>> fields;
    bool valtozat = false;
    bool packed = false;
    uint32_t meret() const {
        uint32_t s = 0;
        for (auto& f : fields) if (f.second.k == TyK::Fixed) s += f.second.fix.bits / 8;
        return s;
    }
};

struct TEnumVariant {
    std::string name;
    RecordId rec;
    std::vector<std::pair<std::string, Ty>> fields;
};
struct TEnum {
    std::string name;
    std::vector<TEnumVariant> variants;
};

struct TGlobal {
    std::string symbol;
    Ty ty;
    ConstVal init;
};

struct TFunction {
    std::string symbol;
    bool is_main = false;
    std::vector<LocalId> params;
    std::vector<Local> locals;
    Ty ret;
    std::vector<TStmt> body;
    bool is_async = false;
    std::optional<std::vector<LocalId>> env;   // lambdánál az elkapott változók
    std::optional<std::string> bpf;
    bool csak_bpf = false;
};

struct TProgram {
    std::vector<TRecord> records;
    std::vector<TGlobal> globals;
    std::vector<TFunction> functions;
    std::vector<std::string> konyvtarak;
    std::vector<BpfMap> bpf_mapok;
    std::vector<BpfProgram> bpf_programok;
    std::vector<std::pair<std::string, std::filesystem::path>> forrasok;
    std::vector<std::string> initek;
};
