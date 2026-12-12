// Tokenek (a Rust `token.rs` portja).
#pragma once
#include <cstdint>
#include <optional>
#include <string>
#include <tuple>
#include <vector>
#include "error.hpp"

enum class TK {
    // Literálok és nevek
    Int, Float, Str,
    Beagyazott,  // `$"…{kif}…"`: darabok
    Ident,
    Atom,        // `:nev`
    // Kulcsszavak
    Module, Use, As, Pub, Const, Record, Enum, Match, Async, Await, Try, Fn, Return, If, Elif, Else,
    While, For, In, Break, Continue, True, False, And, Or, Not,
    // Operátorok és írásjelek
    Plus, Minus, Star, PlusWrap, MinusWrap, StarWrap, Slash, Percent, EqEq, NotEq, Bang, Lt, Le, Gt, Ge,
    Assign, LParen, RParen, LBracket, RBracket, LBrace, RBrace, Comma, Bar, Pipe, At, Colon, ColonAssign,
    Dot, DotDot, Arrow, FatArrow,
    // Szerkezeti tokenek
    Newline, Indent, Dedent, Eof,
};

// Beágyazott szöveg egy darabja: (kifejezés-e, szöveg/forrás, hely)
struct Darab {
    bool kif;
    std::string szoveg;
    Pos pos;
};

struct TokenKind {
    TK k = TK::Eof;
    int64_t i = 0;      // Int
    double f = 0;       // Float
    std::string s;      // Str, Ident, Atom
    std::vector<Darab> b;  // Beagyazott

    TokenKind() = default;
    TokenKind(TK k_) : k(k_) {}
    static TokenKind Int(int64_t v) { TokenKind t(TK::Int); t.i = v; return t; }
    static TokenKind Float(double v) { TokenKind t(TK::Float); t.f = v; return t; }
    static TokenKind Str(std::string v) { TokenKind t(TK::Str); t.s = std::move(v); return t; }
    static TokenKind Ident(std::string v) { TokenKind t(TK::Ident); t.s = std::move(v); return t; }
    static TokenKind Atom(std::string v) { TokenKind t(TK::Atom); t.s = std::move(v); return t; }
    static TokenKind Beagyazott(std::vector<Darab> v) { TokenKind t(TK::Beagyazott); t.b = std::move(v); return t; }

    static std::optional<TokenKind> keyword(const std::string& word);
    // Rövid leírás hibaüzenetekhez.
    std::string describe() const;
    const char* symbol() const;

    // PartialEq (a Beagyazott darabjait is összeveti)
    bool operator==(const TokenKind& o) const;
    bool is(TK x) const { return k == x; }
};

std::string rust_f64(double v);

struct Token {
    TokenKind kind;
    Pos pos;
    Token(TokenKind k, Pos p) : kind(std::move(k)), pos(p) {}
};
