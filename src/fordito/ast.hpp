// Szintaxisfa (a Rust `ast.rs` portja). A Rust enumok itt címkézett szerkezetek: a `kind` mondja meg,
// melyik mező érvényes. A fa mélyen másolható (Box).
#pragma once
#include <cstdint>
#include <optional>
#include <string>
#include <utility>
#include <vector>
#include "box.hpp"
#include "error.hpp"

struct Expr;
struct Stmt;
struct TypeExpr;
struct Pattern;

using NevPos = std::pair<std::string, Pos>;

// ---------- típusok ----------
enum class TEK { Named, Applied, List, Fn, Fallible, Map, Tuple };

struct TypeExpr {
    TEK kind = TEK::Named;
    Pos pos;
    std::vector<std::string> path;       // Named, Applied
    std::vector<TypeExpr> args;          // Applied (paraméterek), Fn (paraméterek), Tuple (elemek)
    Box<TypeExpr> a, b;                  // List: a | Fn: b=ret (opcionális) | Fallible: a=érték, b=hibatípus (opcionális) | Map: a=kulcs, b=érték
};

// ---------- kifejezések ----------
enum class UnOp { Neg, Not };
enum class BinOp { Add, Sub, Mul, WrapAdd, WrapSub, WrapMul, Div, Mod, Eq, Ne, Lt, Le, Gt, Ge, And, Or };

struct Arg {
    std::optional<NevPos> name;  // név szerinti argumentum
    Box<Expr> value;
};

struct LambdaParam {
    std::string name;
    std::optional<TypeExpr> ty;
    Pos pos;
};

struct LambdaBody {
    bool is_block = false;
    Box<Expr> expr;            // =>kifejezés
    std::vector<Stmt> block;   // => sorvége + blokk
};

enum class EK { Int, Float, Bool, Str, Name, Field, Index, List, Tuple, Map, Unary, Await, Try, Else,
                Binary, Call, Lambda, Atom, AsyncInditas };

struct Expr {
    EK kind = EK::Int;
    Pos pos;
    int64_t i = 0;                    // Int
    double f = 0;                     // Float
    bool b = false;                   // Bool | AsyncInditas.halasztott | Lambda.is_async
    std::string s;                    // Str, Name, Field (mező neve), Atom
    Box<Expr> x, y;                   // Field/Unary/Await/Try/Else: x | Index/Binary: x,y | Call: x=callee | AsyncInditas: x=func
    std::vector<Expr> list;           // List, Tuple, AsyncInditas.args
    std::vector<std::pair<Expr, Expr>> map;  // Map
    UnOp unop = UnOp::Neg;
    BinOp binop = BinOp::Add;
    std::vector<Arg> args;            // Call
    std::optional<NevPos> err;        // Else
    LambdaBody handler;               // Else: kezelő | Lambda: törzs
    std::vector<LambdaParam> params;  // Lambda
};

// ---------- minták, utasítások ----------
enum class PK { Wild, Lit, Variant, Tuple, Name };

struct Pattern {
    PK kind = PK::Wild;
    Pos pos;
    Box<Expr> lit;                    // Lit
    std::vector<std::string> path;    // Variant
    std::vector<NevPos> binds;        // Variant
    std::vector<Pattern> elems;       // Tuple
    std::string name;                 // Name
};

struct MatchArm {
    std::vector<Pattern> patterns;
    std::optional<Expr> guard;
    std::vector<Stmt> body;
};

struct Atiranyitas {
    int64_t fd = 1;
    bool hozzafuz = false;
    Box<Expr> cel;
    Pos pos;
};

struct Branch {
    Expr cond;
    std::vector<Stmt> body;
};

enum class SK { Let, Assign, If, While, For, Break, Continue, Return, LetTuple, Match, Expr, Atiranyit };

struct Stmt {
    SK kind = SK::Break;
    Pos pos;
    std::string name;                       // Let
    std::optional<TypeExpr> ty;             // Let
    Box<Expr> value;                        // Let, Assign (érték), Return (opcionális), LetTuple, Match, Expr, Atiranyit(expr)
    Box<Expr> target;                       // Assign: cél | While: cond | For: iter
    Box<Expr> range_end;                    // For (opcionális)
    std::vector<Branch> branches;           // If
    std::optional<std::vector<Stmt>> else_body;  // If
    std::vector<Stmt> body;                 // While, For
    std::vector<NevPos> vars;               // For: változók | LetTuple: nevek
    std::vector<MatchArm> arms;             // Match
    std::vector<Atiranyitas> celok;         // Atiranyit
};

// ---------- modulszintű elemek ----------
struct Param {
    std::string name;
    TypeExpr ty;
    Pos pos;
};

struct Field {
    std::string name;
    TypeExpr ty;
    Pos pos;
};

struct Function {
    std::string name;
    std::vector<Param> params;
    std::optional<TypeExpr> ret;
    std::vector<Stmt> body;
    bool is_public = false;
    bool is_async = false;
    std::optional<NevPos> bpf;
    std::vector<std::string> tipus_parameterek;
    std::vector<std::optional<NevPos>> megkotesek;
    Pos pos;
};

struct Binding {
    std::string name;
    std::optional<TypeExpr> ty;
    Expr value;
    bool is_public = false;
    Pos pos;
};

struct Record {
    std::string name;
    std::vector<Field> fields;
    bool is_public = false;
    bool packed = false;
    std::vector<std::string> tipus_parameterek;
    std::vector<std::optional<NevPos>> megkotesek;
    Pos pos;
};

struct Extern {
    std::string name;
    std::string konyvtar;
    std::vector<Param> params;
    std::optional<TypeExpr> ret;
    Pos pos;
};

struct Variant {
    std::string name;
    std::vector<Field> fields;
    Pos pos;
};

struct EnumDef {
    std::string name;
    std::vector<Variant> variants;
    bool is_public = false;
    Pos pos;
};

struct Test {
    std::string name;
    std::vector<Stmt> body;
    Pos pos;
};

enum class IK { Function, Const, Global, Record, Extern, Enum, Test, Init };

struct Item {
    IK kind = IK::Function;
    Function function;
    Binding binding;   // Const, Global
    Record record;
    Extern ext;
    EnumDef enum_def;
    Test test;         // Test, Init
};

struct Use {
    std::vector<std::string> path;
    std::optional<std::string> alias;
    std::vector<NevPos> names;
    Pos pos;
    // A név, amellyel a modulra a fájlban hivatkozni lehet.
    const std::string& local_name() const { return alias ? *alias : path.back(); }
};

struct Module {
    std::optional<NevPos> decl;
    bool unsafe_ = false;
    std::vector<Use> uses;
    std::vector<Item> items;
};

// A beépített megkötések és a leírásuk (a hibaüzenethez).
inline const std::pair<const char*, const char*> MEGKOTESEK[] = {
    {"Szam", "szám: int, float, f32 vagy fix szélességű egész"},
    {"Rendezheto", "rendezhető: szám, string vagy atom"},
    {"Kulcs", "szótárkulcs: egész szám, string, bool vagy atom"},
};
