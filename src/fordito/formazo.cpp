#include "formazo.hpp"
#include <algorithm>
#include "codegen_util.hpp"
#include "error.hpp"
#include "lexer.hpp"
#include "szoveg.hpp"
#include "token.hpp"
#include "utf8.hpp"

using std::string;
using std::vector;

namespace {

const vector<string> KULCSSZAVAK = {
    "module", "use", "as", "pub", "const", "record", "enum", "match", "async", "await", "try", "fn", "return", "if",
    "elif", "else", "while", "for", "in", "break", "continue", "and", "or", "not", "test", "assert", "unsafe",
    "extern", "packed", "when",
};

const vector<string> MUVELETEK = {
    ":=", "==", "!=", "<=", ">=", "->", "=>", "+%", "-%", "*%", ">>", "2>", "2>>", "=", "<", ">", "+", "-", "*", "/",
    "%", "|>", "|",
};

bool tartalmaz(const vector<string>& v, const string& s) { return std::find(v.begin(), v.end(), s) != v.end(); }

enum class TT { Szo, Szoveg, Jel };
struct Tok {
    TT t;
    string s;
    bool operator==(const Tok& o) const { return t == o.t && s == o.s; }
};

bool kulcsszo(const Tok& t) { return t.t == TT::Szo && tartalmaz(KULCSSZAVAK, t.s); }
bool muvelet(const Tok& t) { return t.t == TT::Jel && tartalmaz(MUVELETEK, t.s); }
bool jel(const Tok& t, const char* s) { return t.t == TT::Jel && t.s == s; }
bool nyito(const Tok& t) { return jel(t, "(") || jel(t, "[") || jel(t, "{"); }
bool zaro(const Tok& t) { return jel(t, ")") || jel(t, "]") || jel(t, "}"); }

// Kifejezés végén állhat-e a token (utána jöhet a `2>` átirányítás).
bool operandus_vege(const Tok& t) {
    switch (t.t) {
        case TT::Szoveg: return true;
        case TT::Szo: return !kulcsszo(t);
        case TT::Jel: return t.s == ")" || t.s == "]";
    }
    return false;
}

// Zárhat-e operandust a token a lexer atomszabálya szerint.
bool atom_elott_operandus(const Tok& t) {
    switch (t.t) {
        case TT::Szoveg: return true;
        case TT::Szo: {
            auto k = TokenKind::keyword(t.s);
            return !k || k->k == TK::True || k->k == TK::False;
        }
        case TT::Jel: return t.s == ")" || t.s == "]" || t.s == "}";
    }
    return false;
}

string kar_str(const vector<char32_t>& c, size_t a, size_t b) { return utf8_kodol(c, a, b); }

// Egy sor kódrésze és (ha van) a megjegyzés a vele együtt álló szóközökkel.
std::pair<vector<Tok>, string> szetvalaszt(const string& sor) {
    vector<char32_t> c = utf8_dekod(sor);
    vector<Tok> ki;
    size_t i = 0;
    auto at = [&](size_t k) -> char32_t { return k < c.size() ? c[k] : 0xFFFFFFFF; };
    while (i < c.size()) {
        char32_t ch = c[i];
        if (ch == ' ' || ch == '\t' || ch == '\r') { i++; continue; }
        if (ch == '#') {
            size_t kezd = i;
            while (kezd > 0 && c[kezd - 1] == ' ') kezd--;
            return {ki, kar_str(c, kezd, c.size())};
        }
        if (ch == '"' || (ch == '$' && at(i + 1) == '"')) {
            size_t kezd = i;
            if (ch == '$') i++;
            i++;
            // a beágyazott kifejezésekben ({…}) idézőjel is állhat
            int melyseg = 0;
            while (i < c.size()) {
                char32_t d = c[i];
                if (d == '\\') i++;
                else if (d == '{' && ch == '$' && at(i + 1) != '{') melyseg++;
                else if (d == '}' && ch == '$' && melyseg > 0) melyseg--;
                else if (d == '"' && melyseg > 0) {
                    i++;
                    while (i < c.size() && c[i] != '"') {
                        if (c[i] == '\\') i++;
                        i++;
                    }
                } else if (d == '"') break;
                i++;
            }
            i = std::min(i + 1, c.size());
            ki.push_back({TT::Szoveg, kar_str(c, kezd, i)});
            continue;
        }
        // átirányítás: `2>` / `2>>` egybeírva, egy kifejezés után
        if (ch == '2' && at(i + 1) == '>' && !ki.empty() && operandus_vege(ki.back())) {
            size_t n = at(i + 2) == '>' ? 3 : 2;
            ki.push_back({TT::Jel, kar_str(c, i, i + n)});
            i += n;
            continue;
        }
        // atom: `:nev` egy szó, ha az előző token nem zárhat operandust
        if (ch == ':' && i + 1 < c.size() && (unicode_betu(c[i + 1]) || c[i + 1] == '_') &&
            (ki.empty() || !atom_elott_operandus(ki.back()) || (ki.size() == 1 && ki[0] == Tok{TT::Szo, "assert"}))) {
            size_t kezd = i;
            i++;
            while (i < c.size() && (unicode_betu_szam(c[i]) || c[i] == '_')) i++;
            ki.push_back({TT::Szo, kar_str(c, kezd, i)});
            continue;
        }
        if (unicode_betu_szam(ch) || ch == '_') {
            size_t kezd = i;
            bool szam = ch >= '0' && ch <= '9';
            while (i < c.size()) {
                char32_t d = c[i];
                bool folytat = unicode_betu_szam(d) || d == '_'
                    // tizedespont (de nem a `..` tartomány)
                    || (szam && d == '.' && i + 1 < c.size() && c[i + 1] >= '0' && c[i + 1] <= '9')
                    // kitevő előjele: 1e-5
                    || (szam && (d == '-' || d == '+') && (c[i - 1] == 'e' || c[i - 1] == 'E') &&
                        std::none_of(c.begin() + kezd, c.begin() + i, [](char32_t x) { return x == 'x' || x == 'X'; }));
                if (!folytat) break;
                i++;
            }
            ki.push_back({TT::Szo, kar_str(c, kezd, i)});
            continue;
        }
        // két karakteres jelek
        if (i + 1 < c.size()) {
            string ketto = kar_str(c, i, i + 2);
            if (tartalmaz(MUVELETEK, ketto) || ketto == "..") {
                ki.push_back({TT::Jel, ketto});
                i += 2;
                continue;
            }
        }
        ki.push_back({TT::Jel, kar_str(c, i, i + 1)});
        i++;
    }
    return {ki, ""};
}

// Előjelként (egyoperandusú) áll-e a `-` az előző token után.
bool elojel(const Tok* elozo) {
    if (!elozo) return true;
    return muvelet(*elozo) || nyito(*elozo) || jel(*elozo, ",") || jel(*elozo, ":") || kulcsszo(*elozo);
}

// A `(`-tól a párjáig, és utána `=>` áll-e: async lambda. Ha a pár nem ezen a soron záródik, lambdának veszi.
bool async_lambda_jon(const vector<Tok>& tokok, size_t kezd) {
    int melyseg = 0;
    for (size_t i = kezd; i < tokok.size(); i++) {
        if (nyito(tokok[i])) melyseg++;
        else if (zaro(tokok[i])) {
            melyseg--;
            if (melyseg == 0) return i + 1 < tokok.size() && jel(tokok[i + 1], "=>");
        }
    }
    return true;
}

// A tokenek összefűzése a szóközszabályokkal.
string osszefuz(const vector<Tok>& tokok) {
    string ki;
    for (size_t i = 0; i < tokok.size(); i++) {
        const Tok& t = tokok[i];
        const Tok* elozo = i > 0 ? &tokok[i - 1] : nullptr;
        const Tok* elo_elozo = i > 1 ? &tokok[i - 2] : nullptr;
        bool szokoz;
        if (!elozo) szokoz = false;
        else {
            const Tok& p = *elozo;
            bool p_elojel = jel(p, "-") && elojel(elo_elozo);
            if (p_elojel || jel(p, "@") || jel(p, ".") || jel(p, "..") || nyito(p) || jel(p, "!")) szokoz = false;
            else if (zaro(t) || jel(t, ",") || jel(t, ":") || jel(t, ".") || jel(t, "..")) szokoz = false;
            else if (jel(t, "!")) szokoz = muvelet(p);
            else if (jel(t, "-") && elojel(&p)) szokoz = !nyito(p);
            else if (muvelet(t) || muvelet(p)) szokoz = true;
            else if (jel(t, "(") && p.t == TT::Szo && p.s == "async") szokoz = async_lambda_jon(tokok, i);
            else if (jel(t, "(") || jel(t, "[")) {
                szokoz = kulcsszo(p) || jel(p, ",") || jel(p, ":") ||
                         (jel(t, "(") && !tokok.empty() && tokok[0].t == TT::Szo && tokok[0].s == "use");
            } else if (jel(t, "{")) szokoz = !(p.t == TT::Szo && !kulcsszo(p)) || jel(p, ",");
            else szokoz = true;
        }
        if (szokoz) ki += ' ';
        ki += t.s;
    }
    return ki;
}

// Azok a tokenhelyek, ahol egy `>` (vagy a `2`) és az utána álló `>` egybe van írva.
vector<size_t> egybeirt_jelek(const vector<Token>& v) {
    auto operandus_utan = [&](size_t i) {
        return i > 0 && (v[i - 1].kind.k == TK::Ident || v[i - 1].kind.k == TK::Str || v[i - 1].kind.k == TK::RParen ||
                         v[i - 1].kind.k == TK::RBracket) && v[i - 1].pos.line == v[i].pos.line;
    };
    vector<size_t> ki;
    for (size_t i = 0; i + 1 < v.size(); i++) {
        auto& a = v[i];
        auto& b = v[i + 1];
        bool elso = a.kind.k == TK::Gt || (a.kind.k == TK::Int && a.kind.i == 2 && operandus_utan(i));
        if (elso && b.kind.k == TK::Gt && a.pos.line == b.pos.line && a.pos.col + 1 == b.pos.col) ki.push_back(i);
    }
    return ki;
}

bool azonos(const vector<Token>& a, const vector<Token>& b) {
    if (a.size() != b.size()) return false;
    for (size_t i = 0; i < a.size(); i++) if (!(a[i].kind == b[i].kind)) return false;
    return true;
}

}  // namespace

string formaz(const string& src) {
    vector<Token> eredeti;
    try { eredeti = lex(src); } catch (CompileError& e) { throw StrHiba{e.display()}; }
    string ki;
    vector<size_t> blokkok{0};  // az eredeti behúzások
    long melyseg = 0;           // zárójelmélység a sorok között
    size_t utasitas_szint = 0;  // a folytatósorok alapja
    int ures_sorok = 0;
    for (const string& sor : sz_sorok(src)) {
        string tartalom = sz_trim_end(sor);
        if (sz_trim(tartalom).empty()) { ures_sorok++; continue; }
        auto [tokok, megj] = szetvalaszt(tartalom);
        size_t behuzas = tartalom.size() - sz_trim_start(tartalom).size();
        size_t szint;
        if (melyseg > 0) {
            long d = melyseg;
            for (auto& t : tokok) { if (zaro(t)) d--; else break; }
            szint = utasitas_szint * 4 + 4 * (size_t)std::max(d, 0L);
        } else if (tokok.empty()) {
            // csak megjegyzés: a legközelebbi nem nagyobb blokkszinthez igazítva
            size_t k = 0;
            for (size_t j = blokkok.size(); j-- > 0;) if (blokkok[j] <= behuzas) { k = j; break; }
            if (behuzas > blokkok.back()) k = blokkok.size();
            szint = k * 4;
        } else {
            if (behuzas > blokkok.back()) blokkok.push_back(behuzas);
            else while (blokkok.size() > 1 && behuzas < blokkok.back()) blokkok.pop_back();
            utasitas_szint = blokkok.size() - 1;
            szint = utasitas_szint * 4;
        }
        if (ures_sorok > 0 && !ki.empty()) ki += '\n';
        ures_sorok = 0;
        ki += string(szint, ' ');
        string kod = osszefuz(tokok);
        ki += kod;
        if (!megj.empty()) ki += kod.empty() ? sz_trim_start(megj) : megj;
        ki += '\n';
        for (auto& t : tokok) { if (nyito(t)) melyseg++; else if (zaro(t)) melyseg--; }
    }
    // ellenőrzés: azonos tokenek
    vector<Token> uj;
    try { uj = lex(ki); }
    catch (CompileError& e) { throw StrHiba{cat("a formázás érvénytelen forrást adott (", e.display(), ") – ez a formázó hibája")}; }
    if (!azonos(eredeti, uj) || egybeirt_jelek(eredeti) != egybeirt_jelek(uj))
        throw StrHiba{"a formázás megváltoztatná a tokeneket – ez a formázó hibája, a fájl változatlan marad"};
    return ki;
}
