#include "mer.hpp"
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <limits>
#include <map>
#include <sstream>
#include "codegen_util.hpp"
#include "proc.hpp"
#include "szoveg.hpp"

namespace fs = std::filesystem;
using std::string;
using std::vector;

namespace {

// Ennél nagyobb arányú eltérést jelöl meg a jelentés (a mérési zaj fölötti különbség).
const double KUSZOB = 0.10;

string ff(double v, int tizedes) { char b[64]; snprintf(b, sizeof b, "%.*f", tizedes, v); return b; }
size_t kh(const string& s) { size_t n = 0; for (unsigned char c : s) if ((c & 0xC0) != 0x80) n++; return n; }
string bal(const string& s, size_t w) { return s + string(w > kh(s) ? w - kh(s) : 0, ' '); }
string jobb(const string& s, size_t w) { return string(w > kh(s) ? w - kh(s) : 0, ' ') + s; }
string elso_sor(const string& s) { auto v = sz_sorok(s); return v.empty() ? "" : v[0]; }
void kiir(const string& s) { fwrite(s.data(), 1, s.size(), stdout); }
string nev(const fs::path& p) { return p.stem().string(); }

// A C++ pár útja: a program mellett a `cpp/<név>.cpp`.
std::optional<fs::path> cpp_par(const fs::path& forras) {
    if (!forras.has_parent_path()) return std::nullopt;
    fs::path p = forras.parent_path() / "cpp" / (nev(forras) + ".cpp");
    if (fs::is_regular_file(p)) return p;
    return std::nullopt;
}

void cpp_fordit(const fs::path& forras, const fs::path& exe) {
    const char* e = getenv("AURELA_CXX");
    string cxx = e ? e : "clang++";
    ProcKimenet o = proc_futtat({cxx, "-O3", "-march=native", "-std=c++20", "-pthread", forras.string(), "-o", exe.string()});
    if (!o.indult) throw StrHiba{cat("nem indítható a(z) '", cxx, "': ", o.hiba, " (os error ", o.errno_kod, ")")};
    if (o.kod != 0) throw StrHiba{o.err};
}

vector<fs::path> programok(const vector<fs::path>& celok) {
    vector<fs::path> out;
    for (auto& cel : celok) {
        if (fs::is_directory(cel)) {
            vector<fs::path> fs_;
            std::error_code ec;
            for (fs::directory_iterator it(cel, ec); !ec && it != fs::directory_iterator(); it.increment(ec))
                if (it->path().extension() == ".aur") fs_.push_back(it->path());
            if (ec) throw StrHiba{cat("nem olvasható: ", cel.string(), ": ", ec.message())};
            std::sort(fs_.begin(), fs_.end());
            out.insert(out.end(), fs_.begin(), fs_.end());
        } else if (fs::is_regular_file(cel)) out.push_back(cel);
        else throw StrHiba{cat("nem található: ", cel.string())};
    }
    if (out.empty()) throw StrHiba{"nincs mérhető program (.aur fájl) a megadott helyen"};
    return out;
}

// Mentett mérés beolvasása: soronként `név<TAB>ezredmásodperc`, `#` a megjegyzés.
std::map<string, double> beolvas(const fs::path& p) {
    std::ifstream in(p, std::ios::binary);
    if (!in) throw StrHiba{cat("nem olvasható: ", p.string(), ": ", strerror(errno), " (os error ", errno, ")")};
    std::ostringstream ss;
    ss << in.rdbuf();
    std::map<string, double> m;
    for (auto& l : sz_sorok(ss.str())) {
        if (sz_kezdodik(l, "#") || sz_trim(l).empty()) continue;
        StrHiba hiba{cat(p.string(), ": hibás sor: '", l, "'")};
        size_t t = l.find('\t');
        if (t == string::npos) throw hiba;
        string ms = sz_trim(l.substr(t + 1));
        char* vege = nullptr;
        double v = strtod(ms.c_str(), &vege);
        if (ms.empty() || *vege) throw hiba;
        m[l.substr(0, t)] = v;
    }
    return m;
}

void fordit(const fs::path& forras, const fs::path& exe, const fs::path& dir, const MerParameterek& p, const Beallitas& b) {
    if (p.fordito) {
        vector<string> cmd{*p.fordito, "build"};
        for (auto& k : p.kapcsolok) cmd.push_back(k);
        cmd.insert(cmd.end(), {forras.string(), "-o", exe.string()});
        ProcKimenet o = proc_futtat(cmd);
        if (!o.indult) throw StrHiba{cat("nem indítható a(z) '", *p.fordito, "': ", o.hiba, " (os error ", o.errno_kod, ")")};
        if (o.kod != 0) throw StrHiba{o.err};
    } else {
        string ir = compile_to_ir(forras);
        link(ir, dir / "program.ll", exe, b);
    }
}

// A legjobb (legkisebb) futási idő ezredmásodpercben; a program kimenete eldobódik.
double mer_egyet(const fs::path& exe, size_t ismetles) {
    double legjobb = std::numeric_limits<double>::infinity();
    for (size_t i = 0; i < ismetles; i++) {
        auto kezdet = std::chrono::steady_clock::now();
        ProcKimenet o = proc_futtat({exe.string()});
        double ms = std::chrono::duration<double>(std::chrono::steady_clock::now() - kezdet).count() * 1000.0;
        if (!o.indult) throw StrHiba{cat("nem indítható: ", o.hiba, " (os error ", o.errno_kod, ")")};
        if (o.kod != 0) throw StrHiba{cat("a program hibával leállt: ", sz_trim(o.err))};
        legjobb = std::min(legjobb, ms);
    }
    return legjobb;
}

}  // namespace

size_t mer_futtat(const MerParameterek& p, const Beallitas& b) {
    vector<fs::path> fajlok = programok(p.celok);
    std::optional<std::map<string, double>> alap;
    if (p.osszevet) alap = beolvas(*p.osszevet);
    fs::path dir = temp_dir();
    fs::path exe = dir / "mert";
    size_t szeles = 7;
    for (auto& f : fajlok) szeles = std::max(szeles, kh(nev(f)));
    string cpp_fej = p.cpp ? "  " + jobb("C++ (ms)", 10) + "  " + jobb("Aurela/C++", 9) : "";
    if (alap) kiir(bal("program", szeles) + "  " + jobb("most (ms)", 10) + "  " + jobb("alap (ms)", 10) + "  " + jobb("arány", 8) + cpp_fej + "\n");
    else kiir(bal("program", szeles) + "  " + jobb("idő (ms)", 10) + cpp_fej + "\n");
    fs::path cpp_exe = dir / "mert_cpp";
    vector<double> cpp_osszes;
    vector<std::pair<string, double>> eredmenyek;
    size_t lassabb = 0, hibas = 0;
    for (auto& f : fajlok) {
        string n = nev(f);
        double ms;
        try {
            fordit(f, exe, dir, p, b);
            ms = mer_egyet(exe, p.ismetles);
        } catch (StrHiba& e) {
            kiir(cat(bal(n, szeles), "  HIBA: ", elso_sor(e.msg), "\n"));
            hibas++;
            continue;
        }
        string cpp_oszlop;
        if (p.cpp) {
            auto par = cpp_par(f);
            if (!par) cpp_oszlop = "  " + jobb("–", 10) + "  " + jobb("nincs pár", 9);
            else {
                try {
                    cpp_fordit(*par, cpp_exe);
                    double c = mer_egyet(cpp_exe, p.ismetles);
                    cpp_osszes.push_back(ms / c);
                    string jel = ms / c < 1.0 - KUSZOB ? "  Aurela gyorsabb" : ms / c > 1.0 + KUSZOB ? "  C++ gyorsabb" : "";
                    // a kézzel szálakra bontott C++ változat (`<név>.szalak.cpp`), ha van
                    string szalak;
                    fs::path sz = *par;
                    sz.replace_extension("szalak.cpp");
                    if (fs::is_regular_file(sz)) {
                        try {
                            cpp_fordit(sz, cpp_exe);
                            double cs = mer_egyet(cpp_exe, p.ismetles);
                            szalak = cat("  (C++ std::thread: ", ff(cs, 2), " ms, ", ff(ms / cs, 2), "x)");
                        } catch (StrHiba&) {}
                    }
                    cpp_oszlop = "  " + jobb(ff(c, 2), 10) + "  " + jobb(ff(ms / c, 2), 8) + "x" + jel + szalak;
                } catch (StrHiba& e) {
                    cpp_oszlop = cat("  C++ HIBA: ", elso_sor(e.msg));
                }
            }
        }
        if (alap) {
            auto it = alap->find(n);
            if (it != alap->end()) {
                double regi = it->second, arany = ms / regi;
                string jel;
                if (arany > 1.0 + KUSZOB) { lassabb++; jel = "  LASSABB"; }
                else if (arany < 1.0 - KUSZOB) jel = "  gyorsabb";
                kiir(bal(n, szeles) + "  " + jobb(ff(ms, 2), 10) + "  " + jobb(ff(regi, 2), 10) + "  " + jobb(ff(arany, 2), 7) + "x" + jel + cpp_oszlop + "\n");
            } else kiir(bal(n, szeles) + "  " + jobb(ff(ms, 2), 10) + "  " + jobb("–", 10) + "  " + jobb("új", 8) + cpp_oszlop + "\n");
        } else kiir(bal(n, szeles) + "  " + jobb(ff(ms, 2), 10) + cpp_oszlop + "\n");
        eredmenyek.emplace_back(n, ms);
    }
    std::error_code ec;
    fs::remove_all(dir, ec);
    if (!cpp_osszes.empty()) {
        // mértani közép: az arányok átlagolásának szokásos módja
        double s = 0;
        for (double a : cpp_osszes) s += std::log(a);
        double kozep = std::exp(s / (double)cpp_osszes.size());
        kiir(cat("\nAurela/C++ mértani közép: ", ff(kozep, 2), "x (", cpp_osszes.size(), " program)\n"));
    }
    if (p.ment) {
        string s = cat("# aurela mer – fordító: ", p.fordito ? *p.fordito : string("aurela ") + AURELA_VERSION, "; ismétlés: ", p.ismetles, " (a legjobb idő, ms)\n");
        for (auto& [n, ms] : eredmenyek) s += cat(n, "\t", ff(ms, 3), "\n");
        std::ofstream out(*p.ment, std::ios::binary | std::ios::trunc);
        out << s;
        if (!out) throw StrHiba{cat("nem írható: ", p.ment->string(), ": ", strerror(errno), " (os error ", errno, ")")};
        kiir(cat("\nmentve: ", p.ment->string(), "\n"));
    }
    if (alap) kiir(cat("\n", lassabb, " program a(z) ", ff(KUSZOB * 100.0, 0), "%-os küszöbnél jobban lassabb az alapnál\n"));
    if (hibas > 0) throw StrHiba{cat(hibas, " program nem volt mérhető")};
    return lassabb;
}
