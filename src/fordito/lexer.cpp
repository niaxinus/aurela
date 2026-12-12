// A blokkokat a behúzás jelöli (Python-algoritmus): veremben a nyitott szintek; mélyebb sor
// `Indent`, sekélyebb sor egy vagy több `Dedent`. Zárójelen belül a sortörés és a behúzás nem számít.
#include "lexer.hpp"
#include <cerrno>
#include <cstdlib>
#include "utf8.hpp"

using std::string;
using std::vector;

static bool is_ident_start(char32_t c) { return c == '_' || unicode_betu(c); }
static bool is_ident_char(char32_t c) { return c == '_' || unicode_betu_szam(c); }
static bool is_digit(char32_t c) { return c >= '0' && c <= '9'; }
static bool is_ascii_alnum(char32_t c) { return c < 0x80 && ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || is_digit(c)); }
static bool is_hex(char32_t c) { return is_digit(c) || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F'); }

bool operandus_vege(const TokenKind& k) {
    switch (k.k) {
        case TK::Ident: case TK::Atom: case TK::Int: case TK::Float: case TK::Str: case TK::Beagyazott:
        case TK::True: case TK::False: case TK::RParen: case TK::RBracket: case TK::RBrace:
            return true;
        default: return false;
    }
}

bool atom_johet(const vector<Token>& tokens) {
    if (tokens.empty()) return true;
    const TokenKind& k = tokens.back().kind;
    if (k.k == TK::Ident && k.s == "assert") {
        if (tokens.size() < 2) return true;
        TK p = tokens[tokens.size() - 2].kind.k;
        return p == TK::Newline || p == TK::Indent || p == TK::Dedent;
    }
    return !operandus_vege(k);
}

// u64::from_str_radix: üres, hibás jegy vagy túlcsordulás esetén false
static bool from_radix(const string& d, int radix, uint64_t& out) {
    if (d.empty()) return false;
    unsigned __int128 v = 0;
    for (char c : d) {
        int x;
        if (c >= '0' && c <= '9') x = c - '0';
        else if (c >= 'a' && c <= 'z') x = c - 'a' + 10;
        else if (c >= 'A' && c <= 'Z') x = c - 'A' + 10;
        else return false;
        if (x >= radix) return false;
        v = v * radix + x;
        if (v > UINT64_MAX) return false;
    }
    out = (uint64_t)v;
    return true;
}

// Rust `&str::lines()`
static vector<string> sorok(const string& src) {
    vector<string> v;
    size_t i = 0;
    while (i < src.size()) {
        size_t e = src.find('\n', i);
        size_t end = e == string::npos ? src.size() : e;
        string l = src.substr(i, end - i);
        if (!l.empty() && l.back() == '\r') l.pop_back();
        v.push_back(std::move(l));
        if (e == string::npos) break;
        i = e + 1;
    }
    return v;
}

static bool escape(char32_t e, char32_t& out) {
    switch (e) {
        case 'n': out = '\n'; return true;
        case 't': out = '\t'; return true;
        case 'r': out = '\r'; return true;
        case 'e': out = 0x1b; return true;
        case '\\': out = '\\'; return true;
        case '"': out = '"'; return true;
        case '0': out = 0; return true;
        default: return false;
    }
}

vector<Token> lex(const string& src) {
    vector<Token> tokens;
    vector<size_t> indents{0};
    size_t depth = 0;
    vector<char32_t> open_brackets;
    Pos last_paren(1, 1);
    size_t line_count = 0;

    auto L = sorok(src);
    for (size_t idx = 0; idx < L.size(); idx++) {
        size_t line_no = idx + 1;
        line_count = line_no;
        vector<char32_t> chars = utf8_dekod(L[idx]);
        size_t n = chars.size();
        size_t col = 0;
        auto at = [&](size_t i) -> int64_t { return i < n ? (int64_t)chars[i] : -1; };

        if (depth == 0) {
            while (col < n && (chars[col] == ' ' || chars[col] == '\t')) {
                if (chars[col] == '\t')
                    throw CompileError(Pos(line_no, col + 1), "tabulátor nem használható behúzásra, használj szóközt");
                col++;
            }
            if (col == n || chars[col] == '#' || chars[col] == '\r') continue;
            size_t current = indents.back();
            if (col > current) {
                indents.push_back(col);
                tokens.emplace_back(TokenKind(TK::Indent), Pos(line_no, 1));
            } else if (col < current) {
                while (col < indents.back()) {
                    indents.pop_back();
                    tokens.emplace_back(TokenKind(TK::Dedent), Pos(line_no, col + 1));
                }
                if (col != indents.back())
                    throw CompileError(Pos(line_no, col + 1), "a behúzás nem illeszkedik egyik külső blokk szintjéhez sem");
            }
        }

        while (col < n) {
            char32_t c = chars[col];
            Pos pos(line_no, col + 1);
            int64_t next = at(col + 1);
            auto simple = [&](TK k, size_t len) { tokens.emplace_back(TokenKind(k), pos); col += len; };

            if (c == ' ' || c == '\t' || c == '\r') { col++; continue; }
            if (c == '#') break;
            if (c == '0' && (next == 'x' || next == 'X' || next == 'b' || next == 'B' || next == 'o' || next == 'O')) {
                int radix = (next == 'x' || next == 'X') ? 16 : (next == 'b' || next == 'B') ? 2 : 8;
                col += 2;
                string digits;
                while (col < n && (is_ascii_alnum(chars[col]) || chars[col] == '_')) {
                    if (chars[col] != '_') digits += (char)chars[col];
                    col++;
                }
                uint64_t v;
                if (!from_radix(digits, radix, v))
                    throw CompileError(pos, "hibás " + std::to_string(radix) + "-es számrendszerű szám");
                tokens.emplace_back(TokenKind::Int((int64_t)v), pos);
                continue;
            }
            if (is_digit(c)) {
                size_t start = col;
                string text;
                bool is_float = false;
                auto take_digits = [&]() {
                    while (col < n && (is_digit(chars[col]) || chars[col] == '_')) {
                        if (chars[col] != '_') text += (char)chars[col];
                        col++;
                    }
                };
                take_digits();
                if (col + 1 < n && chars[col] == '.' && is_digit(chars[col + 1])) {
                    is_float = true; text += '.'; col++; take_digits();
                }
                if (col < n && (chars[col] == 'e' || chars[col] == 'E')) {
                    size_t look = col + 1;
                    if (look < n && (chars[look] == '+' || chars[look] == '-')) look++;
                    if (look < n && is_digit(chars[look])) {
                        is_float = true;
                        text += 'e';
                        for (size_t k = col + 1; k < look; k++) text += (char)chars[k];
                        col = look;
                        take_digits();
                    }
                }
                if (col < n && is_ident_char(chars[col]))
                    throw CompileError(Pos(line_no, start + 1), "hibás számliterál");
                if (is_float) {
                    errno = 0;
                    double d = strtod(text.c_str(), nullptr);
                    tokens.emplace_back(TokenKind::Float(d), pos);
                } else {
                    errno = 0;
                    char* endp;
                    long long v = strtoll(text.c_str(), &endp, 10);
                    if (errno == ERANGE) throw CompileError(pos, "a szám túl nagy (legfeljebb 64 bites egész)");
                    tokens.emplace_back(TokenKind::Int(v), pos);
                }
                continue;
            }
            if (is_ident_start(c)) {
                size_t start = col;
                while (col < n && is_ident_char(chars[col])) col++;
                string word = utf8_kodol(chars, start, col);
                auto kw = TokenKind::keyword(word);
                tokens.emplace_back(kw ? *kw : TokenKind::Ident(word), pos);
                continue;
            }
            if (c == '$' && next == '"') {
                vector<Darab> darabok;
                string szoveg;
                col += 2;
                for (;;) {
                    int64_t ch = at(col);
                    if (ch < 0) throw CompileError(pos, "lezáratlan szövegliterál");
                    if (ch == '"') { col++; break; }
                    if (ch == '{' && at(col + 1) == '{') { szoveg += '{'; col += 2; }
                    else if (ch == '}' && at(col + 1) == '}') { szoveg += '}'; col += 2; }
                    else if (ch == '}')
                        throw CompileError(Pos(line_no, col + 1), "magányos '}' a szövegben (kapcsos zárójel: }})");
                    else if (ch == '{') {
                        if (!szoveg.empty()) { darabok.push_back({false, std::move(szoveg), pos}); szoveg.clear(); }
                        size_t kezd = col + 1, j = kezd;
                        int melyseg = 1;
                        bool idezet = false;
                        while (j < n) {
                            char32_t cc = chars[j];
                            if (idezet) {
                                if (cc == '\\') j++;
                                else if (cc == '"') idezet = false;
                            } else if (cc == '"') idezet = true;
                            else if (cc == '{') melyseg++;
                            else if (cc == '}') { melyseg--; if (melyseg == 0) break; }
                            j++;
                        }
                        if (j >= n) throw CompileError(Pos(line_no, col + 1), "lezáratlan { a szövegben");
                        string kif = utf8_kodol(chars, kezd, j);
                        bool ures = true;
                        for (char k : kif) if (!(k == ' ' || k == '\t' || k == '\n' || k == '\r' || k == '\v' || k == '\f')) { ures = false; break; }
                        if (ures) throw CompileError(Pos(line_no, col + 1), "üres {} a szövegben");
                        darabok.push_back({true, std::move(kif), Pos(line_no, kezd + 1)});
                        col = j + 1;
                    } else if (ch == '\\') {
                        char32_t o;
                        if (!escape((char32_t)at(col + 1), o) || at(col + 1) < 0)
                            throw CompileError(Pos(line_no, col + 1), "ismeretlen escape-szekvencia a beágyazott szövegben (lehet: \\n \\t \\r \\e \\0 \\\\ \\\")");
                        utf8_hozzafuz(szoveg, o);
                        col += 2;
                    } else { utf8_hozzafuz(szoveg, (char32_t)ch); col++; }
                }
                if (!szoveg.empty() || darabok.empty()) darabok.push_back({false, std::move(szoveg), pos});
                tokens.emplace_back(TokenKind::Beagyazott(std::move(darabok)), pos);
                continue;
            }
            if (c == '"') {
                col++;
                string value;
                for (;;) {
                    int64_t ch = at(col);
                    if (ch < 0) throw CompileError(pos, "lezáratlan szövegliterál");
                    if (ch == '"') { col++; break; }
                    if (ch == '\\') {
                        int64_t esc = at(col + 1);
                        Pos esc_pos(line_no, col + 1);
                        // hex(from,to): a [from,to) szakasz hexa jegyei (mind legyen, nem üres, belefér a sorba)
                        auto hex = [&](size_t from, size_t to, uint32_t& out) -> bool {
                            if (from > n || to > n || from > to) return false;
                            if (from == to) return false;
                            uint64_t v = 0;
                            for (size_t k = from; k < to; k++) {
                                if (!is_hex(chars[k])) return false;
                                v = v * 16 + (chars[k] <= '9' ? chars[k] - '0' : (chars[k] | 0x20) - 'a' + 10);
                                if (v > 0xFFFFFFFFull) return false;
                            }
                            out = (uint32_t)v;
                            return true;
                        };
                        if (esc == 'x') {
                            uint32_t code;
                            if (!hex(col + 2, col + 4, code) || code > 0x7F)
                                throw CompileError(esc_pos, "a \\x után két hexadecimális jegy jön, legfeljebb 7F (ASCII); más karakterhez: \\u{...}");
                            value += (char)code;
                            col += 4;
                            continue;
                        }
                        if (esc == 'u') {
                            size_t lim = std::min(n, col + 11);
                            size_t end = 0; bool found = false;
                            for (size_t k = col + 3; k < lim; k++) if (chars[k] == '}') { end = k; found = true; break; }
                            uint32_t cp = 0;
                            bool ok = at(col + 2) == '{' && found && hex(col + 3, end, cp) &&
                                      cp <= 0x10FFFF && !(cp >= 0xD800 && cp <= 0xDFFF);
                            if (!ok) throw CompileError(esc_pos, "a \\u után kapcsos zárójelben egy Unicode-kód jön, pl. \\u{e9}");
                            utf8_hozzafuz(value, (char32_t)cp);
                            col = end + 1;
                            continue;
                        }
                        char32_t o;
                        if (esc < 0 || !escape((char32_t)esc, o))
                            throw CompileError(esc_pos, "ismeretlen escape-szekvencia (lehet: \\n \\t \\r \\e \\0 \\\\ \\\" \\xHH \\u{...})");
                        utf8_hozzafuz(value, o);
                        col += 2;
                    } else { utf8_hozzafuz(value, (char32_t)ch); col++; }
                }
                tokens.emplace_back(TokenKind::Str(std::move(value)), pos);
                continue;
            }
            if (c == '(' || c == '[' || c == '{') {
                depth++;
                last_paren = pos;
                open_brackets.push_back(c);
                simple(c == '(' ? TK::LParen : c == '[' ? TK::LBracket : TK::LBrace, 1);
                continue;
            }
            if (c == ')' || c == ']' || c == '}') {
                char32_t want = c == ')' ? '(' : c == ']' ? '[' : '{';
                TK kind = c == ')' ? TK::RParen : c == ']' ? TK::RBracket : TK::RBrace;
                bool ok = !open_brackets.empty() && open_brackets.back() == want;
                if (!open_brackets.empty()) open_brackets.pop_back();
                if (!ok) { string s; utf8_hozzafuz(s, c); throw CompileError(pos, "nyitópár nélküli '" + s + "'"); }
                depth--;
                simple(kind, 1);
                continue;
            }
            switch (c) {
                case '+': if (next == '%') simple(TK::PlusWrap, 2); else simple(TK::Plus, 1); continue;
                case '*': if (next == '%') simple(TK::StarWrap, 2); else simple(TK::Star, 1); continue;
                case '/': simple(TK::Slash, 1); continue;
                case '%': simple(TK::Percent, 1); continue;
                case ',': simple(TK::Comma, 1); continue;
                case '|': if (next == '>') simple(TK::Pipe, 2); else simple(TK::Bar, 1); continue;
                case '@': simple(TK::At, 1); continue;
                case ':':
                    if (next == '=') { simple(TK::ColonAssign, 2); continue; }
                    if (next >= 0 && is_ident_start((char32_t)next) && atom_johet(tokens)) {
                        size_t start = col + 1;
                        col = start;
                        while (col < n && is_ident_char(chars[col])) col++;
                        tokens.emplace_back(TokenKind::Atom(utf8_kodol(chars, start, col)), pos);
                        continue;
                    }
                    simple(TK::Colon, 1); continue;
                case '.': if (next == '.') simple(TK::DotDot, 2); else simple(TK::Dot, 1); continue;
                case '-':
                    if (next == '>') simple(TK::Arrow, 2);
                    else if (next == '%') simple(TK::MinusWrap, 2);
                    else simple(TK::Minus, 1);
                    continue;
                case '=':
                    if (next == '=') simple(TK::EqEq, 2);
                    else if (next == '>') simple(TK::FatArrow, 2);
                    else simple(TK::Assign, 1);
                    continue;
                case '!': if (next == '=') simple(TK::NotEq, 2); else simple(TK::Bang, 1); continue;
                case '<': if (next == '=') simple(TK::Le, 2); else simple(TK::Lt, 1); continue;
                case '>': if (next == '=') simple(TK::Ge, 2); else simple(TK::Gt, 1); continue;
                default: {
                    string s; utf8_hozzafuz(s, c);
                    throw CompileError(pos, "ismeretlen karakter: '" + s + "'");
                }
            }
        }

        if (depth == 0) tokens.emplace_back(TokenKind(TK::Newline), Pos(line_no, n + 1));
    }

    if (depth > 0) throw CompileError(last_paren, "lezáratlan zárójel");
    Pos end(line_count + 1, 1);
    while (indents.size() > 1) { indents.pop_back(); tokens.emplace_back(TokenKind(TK::Dedent), end); }
    tokens.emplace_back(TokenKind(TK::Eof), end);
    return tokens;
}
