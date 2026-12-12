#include "token.hpp"
#include <cstdio>
#include <cstring>

std::optional<TokenKind> TokenKind::keyword(const std::string& w) {
    static const struct { const char* n; TK k; } T[] = {
        {"module", TK::Module}, {"use", TK::Use}, {"as", TK::As}, {"pub", TK::Pub}, {"const", TK::Const},
        {"record", TK::Record}, {"enum", TK::Enum}, {"match", TK::Match}, {"async", TK::Async},
        {"await", TK::Await}, {"try", TK::Try}, {"fn", TK::Fn}, {"return", TK::Return}, {"if", TK::If},
        {"elif", TK::Elif}, {"else", TK::Else}, {"while", TK::While}, {"for", TK::For}, {"in", TK::In},
        {"break", TK::Break}, {"continue", TK::Continue}, {"true", TK::True}, {"false", TK::False},
        {"and", TK::And}, {"or", TK::Or}, {"not", TK::Not},
    };
    for (auto& e : T) if (w == e.n) return TokenKind(e.k);
    return std::nullopt;
}

const char* TokenKind::symbol() const {
    switch (k) {
        case TK::Module: return "module"; case TK::Use: return "use"; case TK::As: return "as";
        case TK::Pub: return "pub"; case TK::Const: return "const"; case TK::Record: return "record";
        case TK::Enum: return "enum"; case TK::Match: return "match"; case TK::Async: return "async";
        case TK::Await: return "await"; case TK::Try: return "try"; case TK::Fn: return "fn";
        case TK::Return: return "return"; case TK::If: return "if"; case TK::Elif: return "elif";
        case TK::Else: return "else"; case TK::While: return "while"; case TK::For: return "for";
        case TK::In: return "in"; case TK::Break: return "break"; case TK::Continue: return "continue";
        case TK::And: return "and"; case TK::Or: return "or"; case TK::Not: return "not";
        case TK::Plus: return "+"; case TK::PlusWrap: return "+%"; case TK::MinusWrap: return "-%";
        case TK::StarWrap: return "*%"; case TK::Minus: return "-"; case TK::Star: return "*";
        case TK::Slash: return "/"; case TK::Percent: return "%"; case TK::EqEq: return "==";
        case TK::NotEq: return "!="; case TK::Bang: return "!"; case TK::Lt: return "<"; case TK::Le: return "<=";
        case TK::Gt: return ">"; case TK::Ge: return ">="; case TK::Assign: return "=";
        case TK::LParen: return "("; case TK::RParen: return ")"; case TK::LBracket: return "[";
        case TK::RBracket: return "]"; case TK::LBrace: return "{"; case TK::RBrace: return "}";
        case TK::Comma: return ","; case TK::Bar: return "|"; case TK::Pipe: return "|>"; case TK::At: return "@";
        case TK::Colon: return ":"; case TK::ColonAssign: return ":="; case TK::True: return "true";
        case TK::False: return "false"; case TK::Dot: return "."; case TK::DotDot: return "..";
        case TK::Arrow: return "->"; case TK::FatArrow: return "=>";
        default: return "?";
    }
}

// A Rust `{}` formázása f64-re: a legrövidebb oda-vissza egyező alak, tizedes pont nélkül is (1 → "1").
std::string rust_f64(double v) {
    if (v != v) return "NaN";
    if (v == 1.0 / 0.0) return "inf";
    if (v == -1.0 / 0.0) return "-inf";
    char buf[64];
    for (int p = 1; p <= 17; p++) {
        snprintf(buf, sizeof buf, "%.*e", p - 1, v);
        if (strtod(buf, nullptr) == v) break;
    }
    // buf: d.ddde±x → pozíciós alak (a Rust Display nem használ exponenst)
    std::string s = buf;
    bool neg = s[0] == '-';
    if (neg) s.erase(0, 1);
    size_t e = s.find('e');
    int exp = atoi(s.c_str() + e + 1);
    std::string digs;
    for (size_t i = 0; i < e; i++) if (s[i] != '.') digs += s[i];
    std::string out;
    int n = (int)digs.size();
    if (digs == "0") out = "0";
    else if (exp >= n - 1) out = digs + std::string(exp - (n - 1), '0');
    else if (exp >= 0) out = digs.substr(0, exp + 1) + "." + digs.substr(exp + 1);
    else out = "0." + std::string(-exp - 1, '0') + digs;
    return (neg ? "-" : "") + out;
}

std::string TokenKind::describe() const {
    switch (k) {
        case TK::Int: return "szám (" + std::to_string(i) + ")";
        case TK::Float: return "szám (" + rust_f64(f) + ")";
        case TK::Str: case TK::Beagyazott: return "szöveg";
        case TK::Ident: return "név ('" + s + "')";
        case TK::Atom: return "atom (:" + s + ")";
        case TK::Newline: return "sorvége";
        case TK::Indent: return "behúzás";
        case TK::Dedent: return "blokk vége";
        case TK::Eof: return "fájl vége";
        default: return std::string("'") + symbol() + "'";
    }
}

bool TokenKind::operator==(const TokenKind& o) const {
    if (k != o.k) return false;
    switch (k) {
        case TK::Int: return i == o.i;
        case TK::Float: return f == o.f;
        case TK::Str: case TK::Ident: case TK::Atom: return s == o.s;
        case TK::Beagyazott: {
            if (b.size() != o.b.size()) return false;
            for (size_t n = 0; n < b.size(); n++)
                if (b[n].kif != o.b[n].kif || b[n].szoveg != o.b[n].szoveg || !(b[n].pos == o.b[n].pos)) return false;
            return true;
        }
        default: return true;
    }
}
