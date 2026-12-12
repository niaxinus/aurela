#include "lsp.hpp"
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <map>
#include <optional>
#include <sstream>
#include "codegen_util.hpp"
#include "doksi.hpp"
#include "error.hpp"
#include "formazo.hpp"
#include "lexer.hpp"
#include "loader.hpp"
#include "parser.hpp"
#include "szoveg.hpp"
#include "token.hpp"
#include "typeck.hpp"
#include "utf8.hpp"

namespace fs = std::filesystem;
using std::string;
using std::vector;

namespace {

// ---- egy kis JSON ----

struct Json {
    enum K { Null, Bool, Szam, Szoveg, Lista, Obj } k = Null;
    bool b = false;
    double x = 0;
    string s;
    vector<Json> v;
    vector<std::pair<string, Json>> o;

    static Json null() { return Json(); }
    static Json boolean(bool b_) { Json j; j.k = Bool; j.b = b_; return j; }
    static Json szam(double x_) { Json j; j.k = Szam; j.x = x_; return j; }
    static Json szoveg(string s_) { Json j; j.k = Szoveg; j.s = std::move(s_); return j; }
    static Json lista(vector<Json> v_ = {}) { Json j; j.k = Lista; j.v = std::move(v_); return j; }
    static Json obj(vector<std::pair<string, Json>> o_) { Json j; j.k = Obj; j.o = std::move(o_); return j; }

    const Json& get(const string& key) const {
        static const Json NULLJ;
        if (k == Obj) for (auto& [n, x_] : o) if (n == key) return x_;
        return NULLJ;
    }
    const string& str() const { static const string E; return k == Szoveg ? s : E; }
    int64_t num() const { return k == Szam ? (int64_t)x : 0; }

    void ki(string& out) const {
        switch (k) {
            case Null: out += "null"; break;
            case Bool: out += b ? "true" : "false"; break;
            case Szam:
                if (std::trunc(x) == x && std::fabs(x) < 1e15) out += std::to_string((int64_t)x);
                else out += rust_f64(x);
                break;
            case Szoveg:
                out += '"';
                for (char32_t c : utf8_dekod(s)) {
                    if (c == '"') out += "\\\"";
                    else if (c == '\\') out += "\\\\";
                    else if (c == '\n') out += "\\n";
                    else if (c == '\r') out += "\\r";
                    else if (c == '\t') out += "\\t";
                    else if (c < 0x20) { char buf[16]; snprintf(buf, sizeof buf, "\\u%04x", (unsigned)c); out += buf; }
                    else utf8_hozzafuz(out, c);
                }
                out += '"';
                break;
            case Lista:
                out += '[';
                for (size_t i = 0; i < v.size(); i++) { if (i) out += ','; v[i].ki(out); }
                out += ']';
                break;
            case Obj:
                out += '{';
                for (size_t i = 0; i < o.size(); i++) {
                    if (i) out += ',';
                    Json::szoveg(o[i].first).ki(out);
                    out += ':';
                    o[i].second.ki(out);
                }
                out += '}';
                break;
        }
    }
};

struct Elemzo {
    const string& b;
    size_t i = 0;
    void ures() { while (i < b.size() && (b[i] == ' ' || b[i] == '\t' || b[i] == '\n' || b[i] == '\r' || b[i] == '\f')) i++; }
    static std::optional<unsigned> hex4(const string& b, size_t at) {
        if (at + 4 > b.size()) return std::nullopt;
        unsigned v = 0;
        for (size_t j = at; j < at + 4; j++) {
            char c = b[j];
            int d = c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
            if (d < 0) return std::nullopt;
            v = v * 16 + d;
        }
        return v;
    }
    std::optional<Json> ertek() {
        ures();
        if (i >= b.size()) return std::nullopt;
        char c = b[i];
        if (c == '{') {
            i++;
            vector<std::pair<string, Json>> v;
            while (true) {
                ures();
                if (i < b.size() && b[i] == '}') { i++; return Json::obj(std::move(v)); }
                auto k = ertek();
                if (!k || k->k != Json::Szoveg) return std::nullopt;
                ures();
                if (i >= b.size() || b[i] != ':') return std::nullopt;
                i++;
                auto x = ertek();
                if (!x) return std::nullopt;
                v.emplace_back(k->s, std::move(*x));
                ures();
                if (i >= b.size()) return std::nullopt;
                if (b[i] == ',') i++;
                else if (b[i] != '}') return std::nullopt;
            }
        }
        if (c == '[') {
            i++;
            vector<Json> v;
            while (true) {
                ures();
                if (i < b.size() && b[i] == ']') { i++; return Json::lista(std::move(v)); }
                auto x = ertek();
                if (!x) return std::nullopt;
                v.push_back(std::move(*x));
                ures();
                if (i >= b.size()) return std::nullopt;
                if (b[i] == ',') i++;
                else if (b[i] != ']') return std::nullopt;
            }
        }
        if (c == '"') {
            i++;
            string s;
            while (i < b.size() && b[i] != '"') {
                if (b[i] == '\\') {
                    i++;
                    if (i >= b.size()) return std::nullopt;
                    char e = b[i];
                    if (e == 'n') s += '\n';
                    else if (e == 't') s += '\t';
                    else if (e == 'r') s += '\r';
                    else if (e == 'b') s += (char)8;
                    else if (e == 'f') s += (char)12;
                    else if (e == 'u') {
                        auto h = hex4(b, i + 1);
                        if (!h) return std::nullopt;
                        unsigned k = *h;
                        i += 4;
                        if (k >= 0xD800 && k < 0xDC00 && b.compare(i + 1, 2, "\\u") == 0) {
                            auto h2 = hex4(b, i + 3);
                            if (!h2) return std::nullopt;
                            k = 0x10000 + (k - 0xD800) * 1024 + (*h2 - 0xDC00);
                            i += 6;
                        }
                        bool ervenyes = k < 0xD800 || (k > 0xDFFF && k <= 0x10FFFF);
                        utf8_hozzafuz(s, ervenyes ? (char32_t)k : U'?');
                    } else s += e;
                } else s += b[i];
                i++;
            }
            i++;
            return Json::szoveg(std::move(s));
        }
        if (b.compare(i, 4, "true") == 0 && c == 't') { i += 4; return Json::boolean(true); }
        if (b.compare(i, 5, "false") == 0 && c == 'f') { i += 5; return Json::boolean(false); }
        if (b.compare(i, 4, "null") == 0 && c == 'n') { i += 4; return Json::null(); }
        size_t kezd = i;
        while (i < b.size() && (b[i] == '-' || b[i] == '+' || b[i] == '.' || b[i] == 'e' || b[i] == 'E' || (b[i] >= '0' && b[i] <= '9'))) i++;
        string t = b.substr(kezd, i - kezd);
        char* vege = nullptr;
        double d = strtod(t.c_str(), &vege);
        if (t.empty() || *vege) return std::nullopt;
        return Json::szam(d);
    }
};

std::optional<Json> elemez(const string& s) { Elemzo e{s}; return e.ertek(); }

Json obj(vector<std::pair<string, Json>> v) { return Json::obj(std::move(v)); }
Json sz(const string& s) { return Json::szoveg(s); }
Json n(size_t x) { return Json::szam((double)x); }

Json tartomany(size_t sor, size_t oszlop, size_t sor2, size_t oszlop2) {
    return obj({{"start", obj({{"line", n(sor)}, {"character", n(oszlop)}})},
                {"end", obj({{"line", n(sor2)}, {"character", n(oszlop2)}})}});
}

// ---- a protokoll ----

fs::path uri_ut(const string& uri) {
    string s = sz_kezdodik(uri, "file://") ? uri.substr(7) : uri;
    string ki;
    for (size_t i = 0; i < s.size();) {
        if (s[i] == '%' && i + 2 < s.size()) {
            auto h = Elemzo::hex4("00" + s.substr(i + 1, 2), 0);
            if (h) { ki += (char)*h; i += 3; continue; }
        }
        ki += s[i];
        i++;
    }
    return fs::path(ki);
}

string ut_uri(const fs::path& ut) {
    string ki = "file://";
    for (unsigned char b : ut.string()) {
        if (isalnum(b) || string("/-_.~").find((char)b) != string::npos) ki += (char)b;
        else { char buf[8]; snprintf(buf, sizeof buf, "%%%02X", b); ki += buf; }
    }
    return ki;
}

string fajl_szoveg(const fs::path& f, bool& ok) {
    std::ifstream in(f, std::ios::binary);
    ok = (bool)in;
    std::ostringstream ss;
    ss << in.rdbuf();
    return ss.str();
}

struct Szerver {
    std::map<string, string> dokumentumok;

    void kuld(const Json& uzenet) {
        string s;
        uzenet.ki(s);
        string ki = cat("Content-Length: ", s.size(), "\r\n\r\n", s);
        fwrite(ki.data(), 1, ki.size(), stdout);
        fflush(stdout);
    }
    void valasz(const Json& id, Json eredmeny) {
        kuld(obj({{"jsonrpc", sz("2.0")}, {"id", id}, {"result", std::move(eredmeny)}}));
    }

    string szoveg(const string& uri) {
        auto it = dokumentumok.find(uri);
        if (it != dokumentumok.end()) return it->second;
        bool ok;
        return fajl_szoveg(uri_ut(uri), ok);
    }

    // A fordító első hibája diagnosztikaként (vagy üres lista).
    void diagnosztika(const string& uri) {
        fs::path ut = uri_ut(uri);
        auto it = dokumentumok.find(uri);
        string szov = it != dokumentumok.end() ? it->second : "";
        std::error_code ec;
        fs::path kulcs = fs::canonical(ut, ec);
        if (ec) kulcs = ut;
        std::map<fs::path, string> felulirt;
        felulirt[kulcs] = szov;
        std::optional<string> hiba;
        try {
            auto modulok = load_with(ut, felulirt);
            // a belépő nélküli modulnál (könyvtármodul) a main hiánya nem hiba
            try { check_cel(modulok, false); }
            catch (ModuleError& e) { hiba = modulok[e.module].render_error(e.err); }
        } catch (StrHiba& e) { hiba = e.msg; }
        vector<Json> diag;
        if (hiba) {
            auto sorok = sz_sorok(*hiba);
            string elso = sorok.empty() ? "" : sorok[0];
            // „fájl:sor:oszlop: hiba: üzenet”
            vector<string> reszek;
            size_t p = 0;
            while (reszek.size() < 3) {
                size_t j = elso.find(':', p);
                if (j == string::npos) break;
                reszek.push_back(elso.substr(p, j - p));
                p = j + 1;
            }
            if (reszek.size() == 3) reszek.push_back(elso.substr(p));
            string fajl, uzenet;
            size_t sor = 1, oszlop = 1;
            auto szam = [](const string& t) -> size_t {
                char* v = nullptr;
                unsigned long long r = strtoull(t.c_str(), &v, 10);
                return !t.empty() && !*v && t[0] != '-' && t[0] != '+' ? (size_t)r : 1;
            };
            if (reszek.size() == 4) {
                fajl = reszek[0]; sor = szam(reszek[1]); oszlop = szam(reszek[2]);
                string u = sz_trim(reszek[3]);
                while (sz_kezdodik(u, "hiba:")) u = u.substr(5);
                uzenet = sz_trim(u);
            } else uzenet = elso;
            bool sajat = fs::path(fajl).filename() == ut.filename();
            size_t s = 0, o = 0;
            string u;
            if (sajat) { s = sor > 0 ? sor - 1 : 0; o = oszlop > 0 ? oszlop - 1 : 0; u = uzenet; }
            else u = elso + ": ";
            while (sz_vegzodik(u, ": ")) u.erase(u.size() - 2);
            diag.push_back(obj({{"range", tartomany(s, o, s, o + 1)}, {"severity", n(1)}, {"source", sz("aurela")}, {"message", sz(u)}}));
        }
        kuld(obj({{"jsonrpc", sz("2.0")}, {"method", sz("textDocument/publishDiagnostics")},
                  {"params", obj({{"uri", sz(uri)}, {"diagnostics", Json::lista(std::move(diag))}})}}));
    }
};

struct Elem { string nev; size_t fajta, sor, oszlop; };

// A forrás modulszintű elemei: (név, LSP-fajta, sor 1-től, oszlop 1-től).
vector<Elem> elemek(const string& src) {
    Module m;
    try { m = parse_src(lex(src), src); } catch (CompileError&) { return {}; }
    vector<Elem> ki;
    for (auto& item : m.items) {
        switch (item.kind) {
            case IK::Function: ki.push_back({item.function.name, 12, item.function.pos.line, item.function.pos.col}); break;
            case IK::Record: ki.push_back({item.record.name, 23, item.record.pos.line, item.record.pos.col}); break;
            case IK::Enum: ki.push_back({item.enum_def.name, 10, item.enum_def.pos.line, item.enum_def.pos.col}); break;
            case IK::Const: ki.push_back({item.binding.name, 14, item.binding.pos.line, item.binding.pos.col}); break;
            case IK::Global: ki.push_back({item.binding.name, 13, item.binding.pos.line, item.binding.pos.col}); break;
            case IK::Extern: ki.push_back({item.ext.name, 12, item.ext.pos.line, item.ext.pos.col}); break;
            case IK::Test: ki.push_back({cat("test \"", item.test.name, "\""), 12, item.test.pos.line, item.test.pos.col}); break;
            case IK::Init: ki.push_back({"init", 12, item.test.pos.line, item.test.pos.col}); break;
        }
    }
    return ki;
}

bool betu(char32_t c) { return unicode_betu_szam(c) || c == '_'; }

// A kurzor alatti név és (ha `modul.nev` alakú) a minősítő.
std::optional<std::pair<std::optional<string>, string>> nev_a_kurzornal(const string& src, size_t sor, size_t oszlop) {
    auto sorok = sz_sorok(src);
    if (sor >= sorok.size()) return std::nullopt;
    vector<char32_t> s = utf8_dekod(sorok[sor]);
    size_t a = std::min(oszlop, s.size());
    while (a > 0 && betu(s[a - 1])) a--;
    size_t b = std::min(oszlop, s.size());
    while (b < s.size() && betu(s[b])) b++;
    if (a == b) return std::nullopt;
    string nev = utf8_kodol(s, a, b);
    std::optional<string> minosito;
    if (a > 1 && s[a - 1] == '.') {
        size_t k = a - 1;
        while (k > 0 && betu(s[k - 1])) k--;
        minosito = utf8_kodol(s, k, a - 1);
    }
    return std::make_pair(minosito, nev);
}

// A modul fájlja a `use` sor alapján (a keresési utakon).
std::optional<fs::path> modul_fajl(const string& src, const fs::path& fajl, const string& alias) {
    Module m;
    try { m = parse_src(lex(src), src); } catch (CompileError&) { return std::nullopt; }
    const Use* u = nullptr;
    for (auto& x : m.uses) {
        bool names = std::any_of(x.names.begin(), x.names.end(), [&](auto& nn) { return nn.first == alias; });
        if (x.local_name() == alias || names) { u = &x; break; }
    }
    if (!u) return std::nullopt;
    for (auto& alap : keresesi_utak(fajl)) {
        fs::path p = alap;
        for (auto& t : u->path) p /= t;
        p.replace_extension("aur");
        if (fs::is_regular_file(p)) return p;
    }
    return std::nullopt;
}

struct Def { fs::path fajl; size_t sor, oszlop; };

// A név definíciója.
std::optional<Def> definicio(const string& src, const fs::path& fajl, const std::optional<string>& minosito, const string& nev) {
    string cel_src;
    fs::path cel_fajl;
    if (minosito) {
        auto f = modul_fajl(src, fajl, *minosito);
        if (!f) return std::nullopt;
        bool ok;
        cel_src = fajl_szoveg(*f, ok);
        if (!ok) return std::nullopt;
        cel_fajl = *f;
    } else { cel_src = src; cel_fajl = fajl; }
    for (auto& e : elemek(cel_src)) if (e.nev == nev) return Def{cel_fajl, e.sor, e.oszlop};
    // előtag nélkül importált név: use modul (nev)
    if (!minosito) {
        auto f = modul_fajl(src, fajl, nev);
        if (!f) return std::nullopt;
        bool ok;
        string s2 = fajl_szoveg(*f, ok);
        if (!ok) return std::nullopt;
        for (auto& e : elemek(s2)) if (e.nev == nev) return Def{*f, e.sor, e.oszlop};
    }
    return std::nullopt;
}

}  // namespace

int lsp_futtat() {
    Szerver szerver;
    while (true) {
        // fejléc: Content-Length
        size_t hossz = 0;
        while (true) {
            string sor;
            if (!std::getline(std::cin, sor)) return 0;
            string t = sz_trim(sor);
            if (t.empty()) break;
            if (sz_kezdodik(t, "Content-Length:")) {
                string v = sz_trim(t.substr(15));
                char* e = nullptr;
                unsigned long long r = strtoull(v.c_str(), &e, 10);
                hossz = (!v.empty() && !*e) ? (size_t)r : 0;
            }
        }
        string buf(hossz, '\0');
        std::cin.read(buf.data(), (std::streamsize)hossz);
        if ((size_t)std::cin.gcount() != hossz) return 0;
        auto u = elemez(buf);
        if (!u) continue;
        string modszer = u->get("method").str();
        Json id = u->get("id");
        const Json& p = u->get("params");
        if (modszer == "initialize") {
            szerver.valasz(id, obj({
                {"capabilities", obj({{"textDocumentSync", n(1)}, {"documentSymbolProvider", Json::boolean(true)},
                                      {"definitionProvider", Json::boolean(true)}, {"hoverProvider", Json::boolean(true)},
                                      {"documentFormattingProvider", Json::boolean(true)}})},
                {"serverInfo", obj({{"name", sz("aurela")}, {"version", sz(AURELA_VERSION)}})}}));
        } else if (modszer == "shutdown") szerver.valasz(id, Json::null());
        else if (modszer == "exit") return 0;
        else if (modszer == "textDocument/didOpen") {
            const Json& d = p.get("textDocument");
            string uri = d.get("uri").str();
            szerver.dokumentumok[uri] = d.get("text").str();
            szerver.diagnosztika(uri);
        } else if (modszer == "textDocument/didChange") {
            string uri = p.get("textDocument").get("uri").str();
            const Json& v = p.get("contentChanges");
            if (v.k == Json::Lista && !v.v.empty()) szerver.dokumentumok[uri] = v.v.back().get("text").str();
            szerver.diagnosztika(uri);
        } else if (modszer == "textDocument/didSave") {
            szerver.diagnosztika(p.get("textDocument").get("uri").str());
        } else if (modszer == "textDocument/didClose") {
            szerver.dokumentumok.erase(p.get("textDocument").get("uri").str());
        } else if (modszer == "textDocument/documentSymbol") {
            string uri = p.get("textDocument").get("uri").str();
            string src = szerver.szoveg(uri);
            vector<Json> v;
            for (auto& e : elemek(src)) {
                Json r = tartomany(e.sor - 1, e.oszlop - 1, e.sor - 1, e.oszlop - 1 + utf8_hossz(e.nev));
                v.push_back(obj({{"name", sz(e.nev)}, {"kind", n(e.fajta)}, {"range", r}, {"selectionRange", r}}));
            }
            szerver.valasz(id, Json::lista(std::move(v)));
        } else if (modszer == "textDocument/definition" || modszer == "textDocument/hover") {
            string uri = p.get("textDocument").get("uri").str();
            string src = szerver.szoveg(uri);
            size_t sor = (size_t)p.get("position").get("line").num(), oszlop = (size_t)p.get("position").get("character").num();
            fs::path fajl = uri_ut(uri);
            Json ered = Json::null();
            auto kn = nev_a_kurzornal(src, sor, oszlop);
            std::optional<Def> d;
            if (kn) d = definicio(src, fajl, kn->first, kn->second);
            if (kn && d) {
                if (modszer == "textDocument/definition") {
                    std::error_code ec;
                    fs::path f = fs::canonical(d->fajl, ec);
                    if (ec) f = d->fajl;
                    ered = obj({{"uri", sz(ut_uri(f))},
                                {"range", tartomany(d->sor - 1, d->oszlop - 1, d->sor - 1, d->oszlop - 1 + utf8_hossz(kn->second))}});
                } else {
                    string cel = src;
                    if (d->fajl != fajl) { bool ok; cel = fajl_szoveg(d->fajl, ok); }
                    auto sorok = sz_sorok(cel);
                    string alair = d->sor - 1 < sorok.size() ? sz_trim(sorok[d->sor - 1]) : "";
                    string leiras = doksi_megjegyzes_folotte(sorok, d->sor);
                    string md = cat("```aurela\n", alair, "\n```\n", leiras);
                    ered = obj({{"contents", obj({{"kind", sz("markdown")}, {"value", sz(md)}})}});
                }
            }
            szerver.valasz(id, std::move(ered));
        } else if (modszer == "textDocument/formatting") {
            string uri = p.get("textDocument").get("uri").str();
            string src = szerver.szoveg(uri);
            Json ered;
            try {
                string uj = formaz(src);
                if (uj != src) {
                    size_t sorok = sz_sorok(src).size() + 1;
                    ered = Json::lista({obj({{"range", tartomany(0, 0, sorok, 0)}, {"newText", sz(uj)}})});
                } else ered = Json::lista();
            } catch (StrHiba&) { ered = Json::null(); }
            szerver.valasz(id, std::move(ered));
        } else {
            // ismeretlen kérés: üres válasz (értesítésre nem jár válasz)
            if (id.k != Json::Null) szerver.valasz(id, Json::null());
        }
    }
}
