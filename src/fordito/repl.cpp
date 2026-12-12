#include "repl.hpp"
#include <algorithm>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <sstream>
#include <unistd.h>
#include "codegen_util.hpp"
#include "driver.hpp"
#include "error.hpp"
#include "proc.hpp"
#include "sorszerk.hpp"
#include "szoveg.hpp"
#include "utf8.hpp"

namespace fs = std::filesystem;
using std::string;
using std::vector;

namespace {

const string JELOLO = "\x01" "aurela-repl" "\x01";
const string IO_ALNEV = "__repl_io";
const string ALAP_USE = "use io (print)";

void out(const string& s) { fwrite(s.data(), 1, s.size(), stdout); fflush(stdout); }
void err(const string& s) { fflush(stdout); fwrite(s.data(), 1, s.size(), stderr); fflush(stderr); }

vector<string> szavak_(const string& s, size_t max = SIZE_MAX) {
    vector<string> v;
    std::istringstream is(s);
    string w;
    while (v.size() < max && is >> w) v.push_back(w);
    return v;
}

string behuz(const string& forras, const string& kitoltes) {
    string r;
    for (auto& s : sz_sorok(forras)) { r += kitoltes; r += s; r += '\n'; }
    return r;
}

struct Munkamenet {
    vector<string> hasznalat{ALAP_USE};
    vector<std::pair<string, string>> definiciok;  // (fajta + név, forrás)
    vector<string> utasitasok;

    // A teljes program forrása; `uj` az új utasítás (a jelölő után).
    string forras(const string* uj, bool jelolovel) const {
        string s;
        for (auto& u : hasznalat) { s += u; s += '\n'; }
        if (jelolovel) s += cat("use io as ", IO_ALNEV, "\n");
        for (auto& [k, d] : definiciok) { s += d; s += '\n'; }
        s += "fn main()\n";
        for (auto& u : utasitasok) s += behuz(u, "    ");
        if (jelolovel) {
            s += cat("    ", IO_ALNEV, ".kiir(\"\\x01aurela-repl\\x01\")\n");
            s += cat("    ", IO_ALNEV, ".hibat_ir(\"\\x01aurela-repl\\x01\")\n");
        }
        if (uj) s += behuz(*uj, "    ");
        if (utasitasok.empty() && !uj && !jelolovel) s += "    return\n";
        return s;
    }
};

string nevbol(const string& s) {
    auto c = utf8_dekod(s);
    size_t i = 0;
    while (i < c.size() && (unicode_betu_szam(c[i]) || c[i] == '_')) i++;
    return utf8_kodol(c, 0, i);
}

string csere(string s, const string& mit, const string& mire) {
    if (mit.empty()) return s;
    string r;
    size_t i = 0;
    while (true) {
        size_t j = s.find(mit, i);
        if (j == string::npos) { r.append(s, i, string::npos); break; }
        r.append(s, i, j - i);
        r += mire;
        i = j + mit.size();
    }
    return r;
}

struct Futas { int kod; string kimenet, hibakimenet; };

void nop_kezelo(int) {}

struct Ertelmezo {
    Munkamenet mm;
    fs::path dir;
    Beallitas beallitas;

    string fordit(const string& forras) {
        fs::path f = dir / "repl.aur";
        std::ofstream o(f, std::ios::binary | std::ios::trunc);
        o << forras;
        o.close();
        if (!o) throw StrHiba{cat("nem írható: ", f.string(), ": ", strerror(errno), " (os error ", errno, ")")};
        try { return compile_to_ir(f); }
        catch (StrHiba& e) { throw StrHiba{csere(e.msg, f.string(), "repl")}; }
    }

    Futas futtat(const string& ir) {
        fs::path exe = dir / "program";
        link(ir, dir / "program.ll", exe, beallitas);
        // a Ctrl+C csak a programot állítsa le, a parancsértelmezőt ne (a elkapott jelzés exec-nél alapértelmezésre áll)
        struct sigaction sa{}, regi{};
        sa.sa_handler = nop_kezelo;
        sigemptyset(&sa.sa_mask);
        sigaction(SIGINT, &sa, &regi);
        ProcKimenet k = proc_futtat({exe.string()});
        signal(SIGINT, SIG_DFL);
        if (!k.indult) throw StrHiba{cat("nem indítható a program: ", k.hiba, " (os error ", k.errno_kod, ")")};
        return {k.kod < 0 ? 130 : k.kod, k.out, k.err};
    }

    // Egy bevitel feldolgozása; a kimenetet kiírja.
    void bevisz(const string& bevitel) {
        auto f = repl_fajta(bevitel);
        if (f.fajta == ReplFajta::Hasznalat) {
            // a saját `use io …` felváltja az alapértelmezett `use io (print)`-et
            if (sz_trim(bevitel) == "use io" && std::find(mm.hasznalat.begin(), mm.hasznalat.end(), ALAP_USE) != mm.hasznalat.end()) return;
            auto sz = szavak_(bevitel);
            bool sajat_io = sz.size() > 1 && sz[1] == "io";
            std::optional<size_t> alap;
            if (sajat_io) {
                auto it = std::find(mm.hasznalat.begin(), mm.hasznalat.end(), ALAP_USE);
                if (it != mm.hasznalat.end()) alap = it - mm.hasznalat.begin();
            }
            if (alap) mm.hasznalat.erase(mm.hasznalat.begin() + *alap);
            mm.hasznalat.push_back(sz_trim(bevitel));
            try { string forras = mm.forras(nullptr, false); fordit(forras); }
            catch (StrHiba& e) {
                mm.hasznalat.pop_back();
                if (alap) mm.hasznalat.insert(mm.hasznalat.begin(), ALAP_USE);
                err(e.msg + "\n");
            }
        } else if (f.fajta == ReplFajta::Definicio) {
            std::optional<size_t> regi;
            for (size_t i = 0; i < mm.definiciok.size(); i++) if (mm.definiciok[i].first == f.kulcs) { regi = i; break; }
            std::optional<string> elozo;
            if (regi) elozo = mm.definiciok[*regi].second;
            if (regi) mm.definiciok[*regi].second = bevitel;
            else mm.definiciok.emplace_back(f.kulcs, bevitel);
            // a definíció nem fut, csak a fordítás ellenőrzi (a korábbi utasításokkal együtt)
            try { string forras = mm.forras(nullptr, false); fordit(forras); }
            catch (StrHiba& e) {
                if (regi && elozo) mm.definiciok[*regi].second = *elozo;
                else mm.definiciok.pop_back();
                err(e.msg + "\n");
            }
        } else utasitas(bevitel);
    }

    void utasitas(const string& bevitel) {
        // előbb kifejezésként (az értékét kiírva), ha nem fordul, utasításként
        std::optional<string> ir;
        if (repl_kiirhato(bevitel)) {
            string kiiro = cat(IO_ALNEV, ".print(", sz_trim(bevitel), ")");
            try { ir = fordit(mm.forras(&kiiro, true)); } catch (StrHiba&) {}
        }
        if (!ir) {
            try { ir = fordit(mm.forras(&bevitel, true)); }
            catch (StrHiba& e) { err(e.msg + "\n"); return; }
        }
        Futas f;
        try { f = futtat(*ir); }
        catch (StrHiba& e) { err(e.msg + "\n"); return; }
        auto uj = [&](const string& s) -> string {
            size_t i = s.find(JELOLO);
            if (i == string::npos) return s;  // a korábbi utasítások hibáztak (pl. változott a környezet)
            string utana = s.substr(i + JELOLO.size());
            if (!utana.empty() && utana[0] == '\n') utana.erase(0, 1);
            return utana;
        };
        out(uj(f.kimenet));
        err(uj(f.hibakimenet));
        if (f.kod == 0) mm.utasitasok.push_back(bevitel);
        else if (f.kod == 130) err("megszakítva (az utasítás nem került a munkamenetbe)\n");
        else err(cat("(kilépési kód: ", f.kod, "; az utasítás nem került a munkamenetbe)\n"));
    }

    // Ponttal kezdődő parancs; `false`, ha ki kell lépni.
    bool parancs(const string& sor);
    void betolt(const string& s);
};

const char* SUGO = R"(Aurela interaktív mód. Írj utasítást, kifejezést (az értéke kiíródik) vagy definíciót
(fn, record, enum, const, use). A blokkot (fn, if, for, while, match …) üres sor zárja.
A print alapból elérhető (use io (print)).
Parancsok:
  .sugo            ez a súgó
  .forras          a munkamenet forrása (mint egy .aur fájl)
  .ment <f.aur>    a munkamenet mentése fájlba
  .betolt <f.aur>  egy fájl definícióinak (és a main törzsének) felvétele
  .vissza          az utolsó utasítás törlése
  .torol           mindent töröl
  .kilep           kilépés (vagy Ctrl+D)
Megjegyzés: minden bevitelnél az egész munkamenet újrafordul és lefut, így a korábbi
utasítások mellékhatásai (fájlírás, külső program) megismétlődnek; a kimenetükből csak
az újé látszik. Azonos nevű fn / record / enum / const újradefiniálása felülírja a régit.
A Ctrl+C futás közben a programot állítja le, szerkesztés közben eldobja a bevitelt.
A modulokat (use) az aktuális könyvtárban is keresi.
Szerkesztés: nyilak (fel / le: előzmények, ~/.aurela_elozmeny), Home / End, Del, Tab (4 szóköz),
Ctrl+A / E / K / U / W / L, Ctrl+balra / jobbra: szavanként. A blokkban a behúzás magától kitöltődik.
)";

bool Ertelmezo::parancs(const string& sor) {
    auto sz = szavak_(sor);
    string p = sz.empty() ? "" : sz[0];
    std::optional<string> arg;
    if (sz.size() > 1) arg = sz[1];
    if (p == ".kilep" || p == ".exit" || p == ".q") return false;
    else if (p == ".sugo" || p == ".help") out(SUGO);
    else if (p == ".forras") out(mm.forras(nullptr, false));
    else if (p == ".torol") { mm = Munkamenet(); out("a munkamenet üres\n"); }
    else if (p == ".vissza") {
        if (!mm.utasitasok.empty()) { mm.utasitasok.pop_back(); out("az utolsó utasítás törölve\n"); }
        else out("nincs utasítás\n");
    } else if (p == ".ment") {
        if (!arg) err("használat: .ment <fájl.aur>\n");
        else {
            std::ofstream o(*arg, std::ios::binary | std::ios::trunc);
            o << mm.forras(nullptr, false);
            o.close();
            if (o) out(cat("mentve: ", *arg, "\n"));
            else err(cat("nem írható: ", *arg, ": ", strerror(errno), " (os error ", errno, ")\n"));
        }
    } else if (p == ".betolt") {
        if (!arg) err("használat: .betolt <fájl.aur>\n");
        else {
            std::ifstream in(*arg, std::ios::binary);
            if (!in) err(cat("nem olvasható: ", *arg, ": ", strerror(errno), " (os error ", errno, ")\n"));
            else { std::ostringstream ss; ss << in.rdbuf(); betolt(ss.str()); }
        }
    } else err(cat("ismeretlen parancs: ", p, " (.sugo)\n"));
    return true;
}

// Egy fájl modulszintű elemeinek felvétele; a `main` törzse utasításként kerül be.
void Ertelmezo::betolt(const string& s) {
    vector<string> darab;
    for (auto& sor : sz_sorok(s)) {
        string t = sz_trim(sor);
        if (t.empty() || (sz_kezdodik(t, "#") && !sz_kezdodik(sor, " "))) continue;
        if (sz_kezdodik(sor, " ") && !darab.empty()) { darab.back() += '\n'; darab.back() += sor; }
        else darab.push_back(sor);
    }
    for (auto& d : darab) {
        if (sz_kezdodik(sz_trim_start(d), "module ")) continue;
        if (sz_kezdodik(d, "fn main()")) {
            auto sorok = sz_sorok(d);
            vector<string> torzs(sorok.begin() + std::min<size_t>(1, sorok.size()), sorok.end());
            size_t szint = SIZE_MAX;
            for (auto& t : torzs) szint = std::min(szint, t.size() - sz_trim_start(t).size());
            if (szint == SIZE_MAX) szint = 0;
            string t;
            for (auto& l : torzs) { t += l.substr(std::min(szint, l.size())); t += '\n'; }
            if (!sz_trim(t).empty()) mm.utasitasok.push_back(sz_trim_end(t));
            continue;
        }
        auto f = repl_fajta(d);
        if (f.fajta == ReplFajta::Hasznalat) {
            auto sz = szavak_(d);
            if (sz.size() > 1 && sz[1] == "io") mm.hasznalat.erase(std::remove(mm.hasznalat.begin(), mm.hasznalat.end(), ALAP_USE), mm.hasznalat.end());
            if (std::find(mm.hasznalat.begin(), mm.hasznalat.end(), d) == mm.hasznalat.end()) mm.hasznalat.push_back(d);
        } else if (f.fajta == ReplFajta::Definicio) mm.definiciok.emplace_back(f.kulcs, d);
        else mm.utasitasok.push_back(d);
    }
    try { string forras = mm.forras(nullptr, false); fordit(forras); out("betöltve\n"); }
    catch (StrHiba& e) { err(cat(e.msg, "\n(a betöltött forrás nem fordul; .torol vagy .vissza)\n")); }
}

}  // namespace

ReplFajtaEredmeny repl_fajta(const string& bevitel) {
    string elso = sz_trim_start(bevitel);
    vector<string> szavak = szavak_(elso, 4);
    auto szo = [&](size_t i) -> string { return i < szavak.size() ? szavak[i] : ""; };
    if (szo(0) == "use") return {ReplFajta::Hasznalat, ""};
    if (sz_kezdodik(szo(0), "@")) {
        auto sorok = sz_sorok(bevitel);
        return {ReplFajta::Definicio, cat("@ ", sorok.size() > 1 ? sorok[1] : "")};
    }
    size_t i = szo(0) == "pub" ? 1 : 0;
    string s = szo(i);
    if (s == "fn" || s == "record" || s == "enum" || s == "const") return {ReplFajta::Definicio, cat(s, " ", nevbol(szo(i + 1)))};
    if (s == "async" && szo(i + 1) == "fn") return {ReplFajta::Definicio, cat("fn ", nevbol(szo(i + 2)))};
    if (s == "packed") return {ReplFajta::Definicio, cat("record ", nevbol(szo(i + 2)))};
    if (s == "init" && szavak.size() == 1) return {ReplFajta::Definicio, "init"};
    if (s == "test" && elso.find('"') != string::npos) return {ReplFajta::Definicio, cat("test ", elso)};
    return {ReplFajta::Utasitas, ""};
}

// Kell-e további sort olvasni a bevitelhez (blokk fejsora)?
bool repl_folytatando(const string& elso) {
    string t = sz_trim(elso);
    auto sz = szavak_(t, 1);
    string szo = sz.empty() ? "" : sz[0];
    static const vector<string> kulcs = {"fn", "async", "pub", "record", "packed", "enum", "if", "while", "for", "match",
                                         "cond", "init", "test", "else", "elif", "unsafe"};
    bool kulcsszo = std::find(kulcs.begin(), kulcs.end(), szo) != kulcs.end();
    return (kulcsszo && !sz_kezdodik(t, "async(")) || sz_kezdodik(szo, "@") || sz_vegzodik(t, "=>");
}

int repl_zarojel_melyseg(const string& s) {
    int m = 0;
    bool szovegben = false, vedett = false;
    for (char32_t c : utf8_dekod(s)) {
        if (szovegben) {
            if (vedett) vedett = false;
            else if (c == '\\') vedett = true;
            else if (c == '"') szovegben = false;
        } else {
            if (c == '"') szovegben = true;
            else if (c == '#') break;
            else if (c == '(' || c == '[' || c == '{') m++;
            else if (c == ')' || c == ']' || c == '}') m--;
        }
    }
    return m;
}

// Egyetlen kifejezés-e (ekkor az értékét kiírjuk)? Az értékadás és az átirányítás nem.
bool repl_kiirhato(const string& bevitel) {
    string t = sz_trim(bevitel);
    if (t.find('\n') != string::npos || t.find(":=") != string::npos) return false;
    for (const char* a : {"> \"", ">\"", "< \"", "<\"", ">> ", "2>"}) if (t.find(a) != string::npos) return false;
    auto sz = szavak_(t, 1);
    string elso = sz.empty() ? "" : sz[0];
    return !(elso == "return" || elso == "break" || elso == "continue" || elso == "assert");
}

int repl_futtat(const string& verzio) {
    bool interaktiv = isatty(0);
    // a munkakönyvtár moduljai is elérhetők legyenek
    std::error_code ec;
    string cwd = fs::current_path(ec).string();
    if (ec) throw StrHiba{ec.message()};
    const char* u = getenv("AURELA_UT");
    string ut = u && *u ? cwd + ":" + u : cwd;
    setenv("AURELA_UT", ut.c_str(), 1);
    fs::path dir = fs::temp_directory_path() / cat("aurela-repl-", getpid());
    fs::create_directories(dir, ec);
    if (ec) throw StrHiba{cat("nem hozható létre: ", dir.string(), ": ", ec.message())};
    Ertelmezo e;
    e.dir = dir;
    e.beallitas = Beallitas();
    // a gyors fordítás fontosabb a leggyorsabb kódnál
    if (!getenv("AURELA_PROFIL")) e.beallitas.profil = Profil::Safe;
    if (interaktiv) out(cat("Aurela ", verzio, " – interaktív mód. Súgó: .sugo, kilépés: .kilep vagy Ctrl+D\n"));
    Sorszerk szerk;
    // nullopt: a bemenet vége; {nullopt}: Ctrl+C (a bevitel eldobása)
    using Beolv = std::optional<std::optional<string>>;
    auto beolvas = [&](const string& prompt, const string& elotolt) -> Beolv {
        if (!interaktiv) {
            string s;
            if (!std::getline(std::cin, s)) return std::nullopt;
            if (!s.empty() && s.back() == '\r') s.pop_back();
            return std::optional<string>(s);
        }
        Sor r = szerk.olvas(prompt, elotolt);
        if (r.eredmeny == SorEredmeny::Kesz) return std::optional<string>(r.szoveg);
        if (r.eredmeny == SorEredmeny::Megszakitva) return std::optional<string>();
        return std::nullopt;
    };
    while (true) {
        auto elso_o = beolvas("aurela> ", "");
        if (!elso_o) break;
        if (!*elso_o) continue;
        string elso = **elso_o;
        string t = sz_trim(elso);
        if (t.empty() || sz_kezdodik(t, "#")) continue;
        if (sz_kezdodik(t, ".")) { if (!e.parancs(t)) break; continue; }
        if (t == "exit" || t == "kilep" || t == "exit()") break;
        string bevitel = sz_trim_end(elso);
        bool blokk = repl_folytatando(elso);
        int melyseg = repl_zarojel_melyseg(elso);
        bool vege = false, eldobva = false;
        string elozo = elso;
        while (blokk || melyseg > 0) {
            // a következő sor behúzása: mint az előzőé, blokk fejsora után 4-gyel több
            string behuzas(elozo.size() - sz_trim_start(elozo).size(), ' ');
            if (blokk && repl_folytatando(elozo)) behuzas += "    ";
            if (!blokk) behuzas.clear();
            auto sor_o = beolvas("   ...> ", behuzas);
            if (!sor_o) { vege = true; break; }
            if (!*sor_o) { eldobva = true; break; }
            string sor = **sor_o;
            elozo = sor;
            if (sz_trim(sor).empty() && melyseg <= 0) break;
            melyseg += repl_zarojel_melyseg(sor);
            bevitel += '\n';
            bevitel += sz_trim_end(sor);
            if (!blokk && melyseg <= 0) break;
        }
        if (eldobva) continue;
        // az első sor behúzása ne számítson
        size_t szint = bevitel.size() - sz_trim_start(bevitel).size();
        vector<string> sorok;
        for (auto& s : sz_sorok(bevitel)) {
            if (s.size() >= szint && sz_trim(s.substr(0, szint)).empty()) sorok.push_back(s.substr(szint));
            else sorok.push_back(s);
        }
        e.bevisz(sz_join(sorok, "\n"));
        if (vege) break;
    }
    if (interaktiv) out("\n");
    fs::remove_all(dir, ec);
    return 0;
}
