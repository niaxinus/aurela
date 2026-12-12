// A kódgenerátor belső szerkezetei (a Rust `codegen.rs` portja).
#pragma once
#include <map>
#include <optional>
#include <set>
#include <string>
#include <unordered_map>
#include <vector>
#include "codegen.hpp"
#include "codegen_util.hpp"
#include "gpu.hpp"
#include "typeck.hpp"

using std::optional;
using std::string;
using std::vector;

// Objektumfejléc mérete (rc + típusleíró); utána következnek a mezők.
inline constexpr size_t HEADER = 16;

// ---- szabad segédfüggvények (codegen_h.cpp) ----
string symbol(const string& name);
string escape_name(const string& name);
string llvm_type(const Ty& t);
int64_t kind(const Ty& t);
string type_desc(const string& sym);
string list_type_desc(const TProgram& p, const Ty& elem);
bool lapos_rekord(const TProgram& p, RecordId id);
bool lapos_elem(const TProgram& p, const Ty& t);
bool inline_lista(const TProgram& p, const Ty& t);
bool inline_elem_hely(const TProgram& p, const TPlace& place);
vector<Ty> hely_tipusok(const TProgram& p, const TPlace& place);
optional<size_t> athelyezheto(const TPlace& place, const TExpr& value);
vector<size_t> egyedi_jeloltek(const vector<TStmt>& body, const TExpr* cond);
void hasznalt_globalisok(const TStmt& s, std::set<size_t>& ki);
vector<int64_t> zar_sorszamok(const TProgram& p);
string helyben_nev(const string& func, size_t k);
string inline_lista_tipus(const string& sym);
string tbaa(const Ty& t);
extern const char* const TBAA_LISTA_FEJ;
extern const char* const TBAA_METAADAT;
string task_body(const TFunction& f);
string float_literal(double v);
string encode_bytes(const string& s);
string int_predicate(BinOp op);
string cv_key(const ConstVal& c);
string result_type_desc(const Ty& inner);

struct Gyujt {
    vector<std::optional<size_t>> visszaadott;
    std::set<size_t> irt, kizart;
    std::map<size_t, size_t> osszes, kolcson;
};
Gyujt gyujt(const vector<TStmt>& body, const TExpr* cond);

string par_ciklus(size_t index, ListOp op, const Ty& elem, const Ty& out, const string* kozvetlen);
string gpu_cpu_functions(size_t index, GpuOp op, const Ty& elem, const Ty& elem2, const Ty& out);

struct Codegen {
    const TProgram& program;
    std::unordered_map<string, std::pair<vector<Ty>, Ty>> signatures;
    vector<string> thunks;
    std::map<string, string> rt_decls;
    vector<Site> gpu_sites;
    size_t par_db = 0;
    std::set<size_t> egyedi;
    vector<std::pair<string, size_t>> helyben_kerelmek;
    std::set<std::pair<string, size_t>> helyben_kesz;
    optional<size_t> helyben_mod;
    size_t sor = 0;
    vector<string> statics;
    std::unordered_map<string, string> static_cache;
    string body;
    string extra_allocas;
    vector<string> slots;
    vector<Ty> local_tys;
    size_t tmp_count = 0;
    size_t label_count = 0;
    string current_label;
    bool terminated = false;
    bool is_main = false;
    vector<int64_t> zarak;
    vector<int64_t> global_zar;
    vector<std::pair<string, string>> loops;
    vector<string> atiranyitasok;

    explicit Codegen(const TProgram& p);

//@CODEGEN_DECLS begin
    string tmp();
    string label(const string& base);
    void emit(const string& line);
    string emit_tmp(const string& instr);
    void terminate(const string& line);
    void start_block(const string& lbl);
    void retain(const string& v);
    void release(const string& v);
    string ennes_leiro(const vector<Ty>& tys);
    string cstring(const string& s);
    string const_operand(const ConstVal& c);
    string const_slot(const ConstVal& c);
    string static_object(const ConstVal& c);
    string fn_object(const string& func);
    string closure0_object(const string& fn_symbol);
    string map_type_desc(const Ty& k, const Ty& v);
    string closure_type_desc(const string& func, const vector<TExpr>& captures);
    string function(const TFunction& f);
    void release_locals();
    void release_locals_kiveve(optional<size_t> kiveve);
    void block(const vector<TStmt>& stmts);
    void statement(const TStmt& stmt);
    string place_addr(const TPlace& place, bool create, bool bool_elem);
    string place_unique_object(const TPlace& place);
    string inline_elem_cim(const string& lista, const Ty& lista_ty, const string& i, size_t line);
    bool helyben_modosito(const string& func, size_t k);
    void egyedive(size_t id);
    string field_addr(const string& obj, size_t idx);
    string load_slot(const string& addr, const Ty& ty);
    string load_bajt(const string& addr);
    void store_bajt(const string& addr, const string& v);
    void store_slot(const string& addr, const string& v, const Ty& ty);
    string to_bits(const string& v, const Ty& ty);
    string from_bits(const string& bits, const Ty& ty);
    std::pair<string, bool> expr_borrowed(const TExpr& e);
    void drop_temp(const string& v, bool owned);
    string expr(const TExpr& e);
    string result_is_ok(const string& r);
    string result_take_value(const string& r, const Ty& ty);
    string else_expr(const TExpr& value, optional<LocalId> err_local, const ElseHandler& handler, const Ty& ty);
    string rt_call(const string& func, const vector<TExpr>& args, uint32_t bits, const Ty& ret);
    string call_closure(const string& closure, const vector<string>& args, const Ty& ret);
    string par_op(ListOp op, const TExpr& list, const TExpr& func, const TExpr* init, const Ty& result_ty);
    string list_op(ListOp op, const TExpr& list, const TExpr& func, const TExpr* init, const Ty& result_ty);
    string to_string(const TExpr& inner);
    string kulso_hivas(const string& nev, const vector<TExpr>& args, const Ty& ret);
    void hibaag(const string& feltetel, const string& hivas);
    string fix_kiterjeszt(FixInt f, const string& v);
    string fix_szukit(FixInt f, const string& v);
    string fix_binary(BinOp op, FixInt f, const string& l, const string& r, size_t line);
    string f32_kerekit(const string& v);
    string f32_binary(BinOp op, const string& l, const string& r);
    string atvalt(const string& v, const Ty& honnan, const Ty& hova, size_t line);
    void int_div_check(const string& l, const string& r, size_t line);
    string binary(BinOp op, const Ty& ty, const string& l, const string& r);
    string logical(BinOp op, const TExpr& l, const TExpr& r);
    //@CODEGEN_DECLS end
};
