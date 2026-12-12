// A típusellenőrző belső szerkezetei (nem része a nyilvános felületnek).
#pragma once
#include <deque>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>
#include "ast.hpp"
#include "error.hpp"
#include "kepesseg.hpp"
#include "loader.hpp"
#include "tast.hpp"
#include "typeck.hpp"

using std::optional;
using std::string;
using std::vector;
template <class K, class V> using HMap = std::unordered_map<K, V>;
using TyMap = HMap<string, Ty>;

// ---- modulszintű nyilvántartás ----
struct FnInfo {
    string symbol;
    vector<Ty> params;
    Ty ret;
    bool is_public = false;
    bool is_entry_main = false;
    bool is_async = false;
    optional<string> kulso;  // extern (C) függvény: a könyvtára ("C" a libc); a `symbol` ilyenkor a C-név
    optional<string> bpf;    // `@bpf("…")` jelölésű BPF-program: a jelölés szövege
};

enum class SymK { Function, Const, Global, Record, Enum, GenFn, GenRecord };
struct Symbol {
    SymK k = SymK::Function;
    FnInfo fn;        // Function
    ConstVal value;   // Const
    bool is_public = false;
    size_t id = 0;    // Global, Record, Enum: id | GenFn, GenRecord: idx
    Ty ty;            // Global
    bool pub() const { return k == SymK::Function ? fn.is_public : k == SymK::Global ? false : is_public; }
};

struct ModuleInfo {
    string name;
    HMap<string, Symbol> symbols;
};

// Mire hivatkozik egy importált modulnév.
struct Target {
    bool builtin = false;
    string name;       // beépített modul neve
    size_t module = 0; // saját modul sorszáma
    bool operator==(const Target&) const = default;
    static Target Builtin(string n) { Target t; t.builtin = true; t.name = std::move(n); return t; }
    static Target Module(size_t m) { Target t; t.module = m; return t; }
};

struct Imports {
    HMap<string, Target> aliases, names;
};

struct GenFn { size_t modul; const Function* ast; string symbol; };
struct GenRec { size_t modul; const Record* ast; };
struct FnPeldany { string symbol; vector<Ty> params; Ty ret; bool is_async = false; };

struct FnChecker;

struct Checker {
    const vector<SourceModule>* modules = nullptr;
    std::deque<ModuleInfo> infos;
    HMap<string, size_t> index;
    vector<TRecord> records;
    vector<size_t> record_module;
    vector<std::shared_ptr<Imports>> importok;
    vector<GenFn> gen_fns;
    vector<GenRec> gen_records;
    HMap<string, FnPeldany> fn_peldanyok;
    HMap<string, RecordId> rekord_peldanyok;
    HMap<RecordId, std::pair<size_t, vector<Ty>>> peldany_rekord_info;
    vector<TFunction> peldany_fuggvenyek;
    vector<TGlobal> globals;
    vector<TFunction> functions;
    std::set<string> konyvtarak;
    vector<TEnum> enums;
    vector<size_t> enum_module;
    KepTabla kepessegek;
    vector<BpfMap> bpf_mapok;
    HMap<GlobalId, size_t> bpf_map_of;
    vector<BpfProgram> bpf_programok;
    bool kell_main = true;
    vector<string> initek;

//@CHECKER_DECLS begin
    void module(size_t mi);
    void gyuru(size_t mi, const Binding& b, RecordId rid, string rnev, bool bpf_modul);
    void bpf_program(const string& tipus, Pos jpos, const Function& f, const vector<Ty>& params, const Ty& ret, const string& symbol);
    Imports imports(const Module& ast);
    void check_new_name(size_t mi, const Imports& imports, const string& name, Pos pos);
    Ty resolve_type(size_t mi, const Imports& imports, const TypeExpr& t);
    Ty resolve_type_p(size_t mi, const Imports& imports, const TypeExpr& t, const TyMap& tp);
    optional<string> egyesit(const TypeExpr& te, const Ty& t, const vector<string>& tparams, TyMap& subst);
    RecordId rekord_peldany(size_t gi, vector<Ty> args, Pos pos);
    FnPeldany fn_peldany(size_t gi, vector<Ty> args);
    ConstVal const_value(size_t mi, const Imports& imports, const Binding& b, bool is_const);
    const Symbol* lookup_unqualified(size_t mi, const Imports& imports, const string& name);
    const Symbol* lookup_qualified(const Imports& imports, const string& module, const string& name, Pos pos);
    //@CHECKER_DECLS end
};

// ---- szabad segédfüggvények (typeck_d.cpp) ----
bool is_reserved(const string& name);
CompileError private_error(const string& name, const string& module, Pos pos);
bool tartalmaz_mutatot(const Ty& t);
CompileError mutato_kifele(Pos pos);
TExpr int_expr(int64_t v);
string bpf_map_hiba(const string& nev);
extern const vector<string> SCX_VISSZAHIVASOK;
TFunction packed_olvaso(const TRecord& rec, RecordId rid);
Ty u8_ty();
void megkotes_ellenoriz(const vector<string>& tparams, const vector<optional<NevPos>>& megk, const vector<Ty>& tys, const string& nev, Pos pos);
bool szamtipus(const Ty& t);
optional<Ty> vart_szam(const Ty* expected);
bool szam_literal(const Expr& e);
__int128 literal_ertek(int64_t v);
CompileError tartomany_hiba(Pos pos, __int128 ertek, FixInt f);
void expect(const TExpr& v, const Ty& want, Pos pos);
optional<Ty> binary_type(BinOp op, const Ty& l, const Ty& r);
const char* op_symbol(BinOp op);
ConstVal fold(const TExpr& e);   // hiba: StrHiba
bool always_returns(const vector<Stmt>& stmts);
TStmt ok_return(Ty ty);
bool diverges(const vector<Stmt>& stmts);
bool contains_break(const vector<Stmt>& stmts);
optional<TypeExpr> kifejezes_tipusa(const Expr& e);

struct RendszerFn { const char* rt; vector<Ty> params; Ty ret; };
optional<RendszerFn> rendszer_fn(const string& module, const string& name);
bool builtin_exists(const string& module, const string& name);
optional<TExpr> builtin_const(const string& module, const string& name);
struct StrMethod { const char* rt; vector<Ty> params; Ty ret; };
optional<StrMethod> str_method(const string& name);

// ---- kis építőelemek a típusos fához ----
inline TExpr lokal(LocalId id, const Ty& ty) { TExpr e(XK::Local, ty); e.id = id; return e; }
inline Box<TPlace> hely_lokal(LocalId id, const Ty& ty) { TPlace p; p.root = Root{false, id}; p.root_ty = ty; return Box<TPlace>(std::move(p)); }
inline TStmt store_stmt(Box<TPlace> p, TExpr v) { TStmt s; s.kind = TSK::Store; s.place = std::move(p); s.e = Box<TExpr>(std::move(v)); return s; }
inline TStmt store_local(LocalId id, const Ty& ty, TExpr v) { return store_stmt(hely_lokal(id, ty), std::move(v)); }
inline TExpr binop_expr(BinOp op, TExpr a, TExpr b, Ty ty, size_t line = 0) {
    TExpr e(XK::Binary, std::move(ty)); e.binop = op; e.x = Box<TExpr>(std::move(a)); e.y = Box<TExpr>(std::move(b)); e.line = line; return e;
}
inline TExpr bool_lit(bool v) { TExpr e(XK::Bool, Ty::Bool()); e.b = v; return e; }
inline TExpr wrap1(XK k, Ty ty, TExpr x) { TExpr e(k, std::move(ty)); e.x = Box<TExpr>(std::move(x)); return e; }
inline TExpr rt_call(const string& f, vector<TExpr> args, Ty ty, uint32_t bits = 0) {
    TExpr e(XK::RtCall, std::move(ty)); e.s = f; e.args = std::move(args); e.bits = bits; return e;
}

// ---- függvénytörzsek és kifejezések ----
enum class CK { Function, Cast, Record, Len, Push, Pop, Value, ListOp, Builtin, Rt, ListMut, Valtozat, Packed, Bpf,
                BpfMap, Csatorna, BpfUt, GenFn, GenRecord, TaskGet };

// Egy hívás feloldott célpontja (a Rust `Callee` enum; a `k` mondja meg, mely mezők érvényesek).
struct Callee {
    CK k = CK::Function;
    const FnInfo* f = nullptr;        // Function
    optional<TExpr> recv;             // Function/GenFn: pont-szintaxis fogadója | Len | ListOp: lista | Rt | Bpf | BpfUt | TaskGet
    optional<TExpr> value;            // Value
    Ty ty;                            // Cast: cél | Push, Pop, ListMut: elem | ListOp: elem | BpfMap: kulcs | Bpf: ret | TaskGet: eredmény
    optional<Ty> kiirt;               // GenFn, Csatorna: kiírt típus
    optional<vector<Ty>> kiirt_v;     // GenRecord: kiírt típusok
    optional<TPlace> place;           // Push, Pop, ListMut
    size_t idx = 0;                   // Record: id | GenFn, GenRecord: sablon | Valtozat: enum | Packed: record | BpfMap: map
    string name;                      // Builtin: függvény | Valtozat, Packed, BpfMap: név
    string module;                    // Builtin
    ListOp lop = ListOp::Each;
    ListMut lm = ListMut::Torol;
    BpfOp bop;
    const char* func = "";            // Rt
    vector<Ty> params;                // Rt
    Ty ret;                           // Rt
    uint32_t bits = 0;
    bool sor = false;
    bool mezo = false;
};

struct FnChecker {
    Checker* program;
    size_t module;
    const Imports* imports;
    string symbol;                    // a függvény teljes neve (a lambdák ebből kapnak egyedi nevet)
    vector<Local> locals;
    vector<HMap<string, LocalId>> scopes;
    optional<Ty> ret;                 // None: lambdánál az első `return`-ből kikövetkeztetendő
    bool const_ctx;
    TyMap outer;                      // lambdánál a tartalmazó függvényben látható változók
    vector<std::pair<string, LocalId>> captures;
    std::set<LocalId> captured;
    vector<TFunction> lambdas;
    bool can_await = false;
    size_t loop_depth = 0;
    bool is_main = false;
    bool top_level = false;
    FnKep kep;
    TyMap tp;                         // generikus példányban a típusparaméterek értéke
    optional<Pos> get_hely;

    FnChecker(Checker* program_, size_t module_, const Imports* imports_, string symbol_, optional<Ty> ret_, bool const_ctx_);
    FnChecker(const FnChecker&) = delete;

//@FNCHECKER_DECLS begin
    std::pair<Callee, string> callee(const Expr& callee_e, Pos pos);
    std::pair<Callee, string> method(const Expr& recv, const string& name, Pos pos);
    TExpr call(const Expr& callee_expr, const vector<Arg>& args, Pos pos, const Ty* expected);
    TExpr gen_hivas(size_t gi, optional<TExpr> recv, optional<Ty> kiirt, const vector<Arg>& args, Pos pos, const string& full);
    TExpr gen_rekord(size_t gi, optional<vector<Ty>> kiirt, const string& full, const vector<Arg>& args, Pos pos, const Ty* expected);
    TExpr packed_hivas(RecordId rid, const string& nev, const vector<Arg>& args, const string& full, Pos pos);
    TExpr bpf_fn(const string& name, const vector<Arg>& args, const string& full, Pos pos);
    TExpr make_error(const vector<Arg>& args, Pos pos, const Ty* expected);
    TExpr builtin(const string& module_, const string& name, const vector<Arg>& args, const string& full, Pos pos);
    optional<size_t> enum_of(const Expr& e);
    TExpr valtozat_letrehoz(size_t eid, const string& nev, const vector<Arg>& args, Pos pos, bool hivas);
    TExpr expr_belso(const Expr& e, const Ty* expected);
    TExpr else_expr(const Expr& value, const optional<NevPos>& err, const LambdaBody& handler, Pos pos, bool discard);
    TExpr lambda(const vector<LambdaParam>& params, const LambdaBody& body, bool is_async, const Ty* expected, Pos pos);
    TExpr async_inditas(bool halasztott, const Expr& func, const vector<Expr>& args, Pos pos);
    TExpr ertek_szimbolumbol(const Symbol* sym, const string& full, Pos pos);
    TExpr symbol_value(const Symbol* sym, const string& full, Pos pos);
    void feljegyez(const TExpr& e, Pos pos);
    optional<std::tuple<size_t, Ty, Ty>> bpf_map(const Expr& e);
    optional<RecordId> packed_of(const Expr& e);
    LocalId hidden_local(const string& name, Ty ty);
    vector<TStmt> for_loop(const vector<NevPos>& vars, const Expr& iter, const Expr* range_end, const vector<Stmt>& body, Pos pos);
    vector<TStmt> csatorna_ciklus(const vector<NevPos>& vars, TExpr cs, const Ty& elem, const vector<Stmt>& body, Pos pos);
    Ty ret_ty() const;
    std::pair<TFunction, vector<TFunction>> function(const Function& f, const FnInfo& info);
    optional<LocalId> lookup_local(const string& name) const;
    bool is_variable(const string& name) const;
    optional<LocalId> resolve_var(const string& name);
    const Symbol* module_symbol(const string& name);
    optional<string> module_alias(const Expr& e) const;
    const Symbol* qualified(const string& m, const string& name, Pos pos);
    LocalId declare(const string& name, Ty ty, Pos pos);
    vector<TStmt> block(const vector<Stmt>& stmts);
    TStmt statement(const Stmt& stmt);
    std::pair<TPlace, Ty> place(const Expr& e);
    std::pair<size_t, Ty> field_of(const Ty& ty, const string& field, Pos pos);
    TExpr condition(const Expr& e);
    TExpr value_expect(const Expr& e, const Ty* expected);
    TExpr expr(const Expr& e, const Ty* expected);
    TStmt match_stmt(const Expr& value, const vector<MatchArm>& arms, Pos pos);
    std::pair<optional<TExpr>, bool> minta(const Pattern& p, TExpr hozzaferes, optional<size_t> enum_id, bool felso, bool tobb, std::set<size_t>* latott, vector<std::tuple<string, Pos, TExpr>>& kotesek);
    TExpr bajtok_letrehoz(const vector<Arg>& args, Pos pos);
    TExpr vedett(const vector<Arg>& args, const string& full, Pos pos);
    TExpr gpu(const string& name, const vector<Arg>& args, const string& full, Pos pos);
    TExpr bit(const string& name, const vector<Arg>& args, const string& full, Pos pos);
    TExpr math(const string& name, const vector<Arg>& args, const string& full, Pos pos);
    TExpr list_op(ListOp op, TExpr list, const Ty& elem, const vector<Arg>& args, const string& full, Pos pos);
    TExpr record_ctor(RecordId id, const string& full, const vector<Arg>& args, Pos pos);
    TExpr record_ctor_kesz(RecordId id, const string& full, vector<std::tuple<string, Pos, TExpr, Pos>> ertekek, Pos pos);
    //@FNCHECKER_DECLS end
};

// bpf-környezet metódusai (typeck_d.cpp)
Callee bpf_metodus(BpfKorny k, TExpr v, const string& name, Pos pos);

struct BajtokMethod { const char* rt; vector<Ty> params; Ty ret; bool sor; };
optional<BajtokMethod> bajtok_method(const string& name);
struct ListMethod { const char* rt = ""; vector<Ty> params; Ty ret; uint32_t bits = 0; optional<string> hiba; };
optional<ListMethod> list_method(const string& name, const Ty& elem);
bool megkotes_teljesul(const string& megkotes, const Ty& t);
ConstVal fold_fix(BinOp op, __int128 a, __int128 b, FixInt f);
bool compare(BinOp op, int ord);
