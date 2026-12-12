// A Rust lexer egységtesztjeinek portja.
#include <cstdio>
#include "lexer.hpp"
static int hibak = 0;
#define CHECK(c) do { if (!(c)) { printf("HIBA %d: %s\n", __LINE__, #c); hibak++; } } while (0)
static std::vector<TK> k(const std::string& s) { std::vector<TK> v; for (auto& t : lex(s)) v.push_back(t.kind.k); return v; }
static bool hibas(const std::string& s) { try { lex(s); } catch (CompileError&) { return true; } return false; }
int main() {
    using T = TK;
    CHECK((k("x = 1 + 22 * y") == std::vector<T>{T::Ident, T::Assign, T::Int, T::Plus, T::Int, T::Star, T::Ident, T::Newline, T::Eof}));
    CHECK((k("fn f()\n    if a\n        b\n    c\nd\n") == std::vector<T>{T::Fn, T::Ident, T::LParen, T::RParen, T::Newline, T::Indent, T::If, T::Ident, T::Newline, T::Indent, T::Ident, T::Newline, T::Dedent, T::Ident, T::Newline, T::Dedent, T::Ident, T::Newline, T::Eof}));
    CHECK((k("f(1,\n      2)\n") == std::vector<T>{T::Ident, T::LParen, T::Int, T::Comma, T::Int, T::RParen, T::Newline, T::Eof}));
    CHECK(hibas("(1]"));
    auto t = lex("0xFF 0b1010_1010 0o17 0xFFFFFFFFFFFFFFFF");
    CHECK(t[0].kind.i == 255 && t[1].kind.i == 170 && t[2].kind.i == 15 && t[3].kind.i == -1);
    CHECK(hibas("0b102") && hibas("0x"));
    t = lex("1_000 3.25 1e3 2.5e-2");
    CHECK(t[0].kind.i == 1000 && t[1].kind.f == 3.25 && t[2].kind.f == 1000.0 && t[3].kind.f == 0.025);
    CHECK((k("1.x")[1] == T::Dot));
    CHECK(lex("\"szia\\n\\\"világ\\\"\"")[0].kind.s == "szia\n\"világ\"");
    try { lex("fn f()\n    a\n  b\n"); CHECK(false); } catch (CompileError& e) { CHECK(e.pos == Pos(3, 3)); }
    try { lex("fn f()\n\ta\n"); CHECK(false); } catch (CompileError& e) { CHECK(e.msg.find("tabulátor") != std::string::npos); }
    CHECK((k("x := :ok")[2] == T::Atom));
    CHECK((k("x:int")[1] == T::Colon));
    CHECK((k("{:a: 1}")[1] == T::Atom && k("{:a: 1}")[2] == T::Colon));
    CHECK((k("{(a, b):x}")[6] == T::Colon));
    CHECK((k("x |> f()")[1] == T::Pipe && k("A | B")[1] == T::Bar));
    CHECK(lex("\"\\u{e9}\\x41\"")[0].kind.s == "é" "A");
    CHECK(lex("$\"a{x}b\"")[0].kind.b.size() == 3);
    printf(hibak ? "%d hiba\n" : "lexer: minden teszt rendben\n", hibak);
    return hibak != 0;
}
