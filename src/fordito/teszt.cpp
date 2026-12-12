#include "teszt.hpp"
#include <algorithm>
#include <cstdio>
#include <fstream>
#include <sstream>
#include "codegen_util.hpp"
#include "lexer.hpp"
#include "parser.hpp"
#include "proc.hpp"
#include "szoveg.hpp"

namespace fs = std::filesystem;
using std::string;
using std::vector;

namespace {

// A sikertelen teszt üzenete előtt ez a sor áll a program kimenetén.
const string JELZO = "@@aurela-teszt-hiba@@";

// A belépő modul tesztblokkjainak függvénnyé alakítása; visszaadja a tesztek nevét.
vector<string> atalakit(vector<SourceModule>& modules) {
    SourceModule& entry = modules.back();
    vector<string> nevek;
    vector<Item> items;
    vector<Item> regi = std::move(entry.ast.items);
    entry.ast.items.clear();
    for (auto& item : regi) {
        if (item.kind == IK::Test) {
            Item uj;
            uj.kind = IK::Function;
            Function& f = uj.function;
            f.name = cat("__teszt_", nevek.size());
            TypeExpr t;
            t.kind = TEK::Fallible;
            t.pos = item.test.pos;
            f.ret = t;
            f.body = std::move(item.test.body);
            f.is_public = false;
            f.is_async = true;
            f.pos = item.test.pos;
            items.push_back(std::move(uj));
            nevek.push_back(item.test.name);
        } else if (item.kind == IK::Function && item.function.name == "main") {
            // a program saját main-je helyett a tesztfuttató lesz a belépési pont
        } else items.push_back(std::move(item));
    }
    string futtato = "use io as __tio\nfn main()\n    __a := __tio.argumentumok()\n    __i := -1\n    if len(__a) == 1\n        __i = __a[0].egesz() else => -1\n";
    for (size_t i = 0; i < nevek.size(); i++)
        futtato += cat("    if __i == ", i, "\n        await __teszt_", i, "() else __e =>\n            __tio.print(\"", JELZO, "\")\n            __tio.print(__e)\n            __tio.kilep(1)\n");
    Module parsed = parse_src(lex(futtato), futtato);
    for (auto& u : parsed.uses) entry.ast.uses.push_back(std::move(u));
    for (auto& i : parsed.items) items.push_back(std::move(i));
    entry.ast.items = std::move(items);
    return nevek;
}

// Van-e a fájlban tesztblokk (gyors szöveges előszűrés a könyvtárbejáráshoz).
bool van_teszt(const fs::path& file) {
    std::ifstream f(file, std::ios::binary);
    if (!f) return false;
    std::ostringstream ss;
    ss << f.rdbuf();
    for (auto& l : sz_sorok(ss.str())) if (sz_kezdodik(l, "test \"")) return true;
    return false;
}

void aur_fajlok(const fs::path& dir, vector<fs::path>& out) {
    std::error_code ec;
    fs::directory_iterator it(dir, ec);
    if (ec) return;
    vector<fs::path> entries;
    for (auto& e : it) entries.push_back(e.path());
    std::sort(entries.begin(), entries.end());
    for (auto& p : entries) {
        string name = p.filename().string();
        if (fs::is_directory(p)) {
            if (!sz_kezdodik(name, ".") && name != "target") aur_fajlok(p, out);
        } else if (sz_vegzodik(name, ".aur") && van_teszt(p)) out.push_back(p);
    }
}

string behuz(const string& szoveg) {
    string ki;
    for (auto& l : sz_sorok(sz_trim_end(szoveg))) { ki += "        "; ki += l; ki += '\n'; }
    return ki;
}

void kiir(const string& s) { fwrite(s.data(), 1, s.size(), stdout); }

void fajl_tesztjei(const fs::path& fajl, const fs::path& root, const std::optional<string>& szuro, const Beallitas& b, const fs::path& dir, TesztEredmeny& ossz) {
    kiir(cat(fajl.string(), "\n"));
    fs::path exe = dir / "teszt";
    vector<string> nevek;
    try {
        auto modules = load_from(fajl, root);
        nevek = atalakit(modules);
        if (!nevek.empty()) {
            string ir = compile_modules(modules, fajl);
            link(ir, dir / "teszt.ll", exe, b);
        }
    } catch (StrHiba& e) {
        kiir(cat("  HIBA  a fájl nem fordul le\n", behuz(e.msg), "\n"));
        ossz.hibas++;
        return;
    }
    if (nevek.empty()) { kiir("  (nincs benne teszt)\n"); return; }
    for (size_t i = 0; i < nevek.size(); i++) {
        const string& nev = nevek[i];
        if (szuro && nev.find(*szuro) == string::npos) continue;
        ProcKimenet out = proc_futtat({exe.string(), std::to_string(i)});
        if (!out.indult) {
            kiir(cat("  HIBA  ", nev, "\n        nem indítható a tesztprogram: ", out.hiba, " (os error ", out.errno_kod, ")\n"));
            ossz.hibas++;
            continue;
        }
        const string& so = out.out;
        const string& se = out.err;
        if (out.kod == 0) {
            kiir(cat("  ok    ", nev, "\n"));
            ossz.sikeres++;
            continue;
        }
        ossz.hibas++;
        kiir(cat("  HIBA  ", nev, "\n"));
        // a jelző előtt a teszt saját kimenete, utána az assert / hiba üzenete áll
        string kimenet, uzenet;
        size_t p = so.rfind(JELZO);
        if (p != string::npos) {
            kimenet = so.substr(0, p);
            uzenet = so.substr(p + JELZO.size());
            size_t k = 0;
            while (k < uzenet.size() && uzenet[k] == '\n') k++;
            uzenet = uzenet.substr(k);
        } else kimenet = so;
        kiir(behuz(uzenet));
        if (!sz_trim(se).empty()) kiir(behuz(se));
        if (uzenet.empty() && sz_trim(se).empty()) {
            if (out.kod >= 0) kiir(cat("        a teszt ", out.kod, " kilépési kóddal leállt\n"));
            else kiir("        a tesztet egy jelzés leállította\n");
        }
        if (!sz_trim(kimenet).empty()) kiir(cat("        --- a teszt kimenete ---\n", sz_trim_end(behuz(kimenet)), "\n"));
    }
}

}  // namespace

TesztEredmeny teszt_futtat(const vector<fs::path>& celok, const std::optional<string>& szuro, const Beallitas& b) {
    vector<std::pair<fs::path, fs::path>> fajlok;
    for (auto& cel : celok) {
        if (fs::is_directory(cel)) {
            vector<fs::path> talalt;
            aur_fajlok(cel, talalt);
            for (auto& f : talalt) fajlok.emplace_back(f, cel);
        } else if (fs::is_regular_file(cel)) {
            fajlok.emplace_back(cel, cel.has_parent_path() ? cel.parent_path() : fs::path());
        } else throw StrHiba{cat("nem található: ", cel.string())};
    }
    TesztEredmeny ossz;
    fs::path dir = temp_dir();
    for (auto& [fajl, root] : fajlok) fajl_tesztjei(fajl, root, szuro, b, dir, ossz);
    std::error_code ec;
    fs::remove_all(dir, ec);
    size_t db = ossz.sikeres + ossz.hibas;
    if (db == 0) kiir("nincs futtatható teszt\n");
    else kiir(cat("\n", db, " teszt: ", ossz.sikeres, " sikeres, ", ossz.hibas, " hibás\n"));
    return ossz;
}
