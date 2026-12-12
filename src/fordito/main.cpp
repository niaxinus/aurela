// Az `aurela` parancssori felület (a Rust `main.rs` portja).
#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <functional>
#include <csignal>
#include <sstream>
#include <sys/wait.h>
#include <unistd.h>
#include "codegen_util.hpp"
#include "doksi.hpp"
#include "driver.hpp"
#include "embed.hpp"
#include "formazo.hpp"
#include "fuggoseg.hpp"
#include "lsp.hpp"
#include "mer.hpp"
#include "proc.hpp"
#include "repl.hpp"
#include "szoveg.hpp"
#include "teszt.hpp"

#ifndef AURELA_VERSION
#define AURELA_VERSION "4.0.0"
#endif

namespace fs = std::filesystem;
using std::string;
using std::vector;

static const string VERSION = AURELA_VERSION;

static string usage() {
    return cat("Aurela fordító v", VERSION, R"(

Használat:
  aurela                                                interaktív mód (mint a python; súgó: .sugo)
  aurela build <fájl.aur> [-o <kimenet>] [--emit-ll] [kapcsolók]   natív bináris készítése
  aurela build --cel bpf <fájl.aur> [-o <x.bpf.o>]     csak a BPF-programok objektuma (ELF, vizsgálathoz)
  aurela build --cel onallo <fájl.aur> [-o <ki>]       KÍSÉRLETI: libc nélküli statikus bináris (csak a mag és az io.print)
  aurela run [kapcsolók] <fájl.aur> [argumentumok...]   fordítás és azonnali futtatás
  aurela teszt [fájl.aur | könyvtár]... [--szuro <szöveg>] [kapcsolók]   a tesztblokkok (test) futtatása
  aurela mer [fájl.aur | könyvtár]... [--ismetles N] [--ment <fájl>] [--osszevet <fájl>]
             [--fordito <aurela>] [--cpp] [kapcsolók]    futási idők mérése és összevetése
                                                       (--cpp: a cpp/<név>.cpp párral, clang++ -O3)
  aurela ir <fájl.aur>                                 a generált LLVM IR kiírása
  aurela uj <projekt>                                  új Aurela-projekt létrehozása
  aurela bevezeto                                      bevezető: egy óra alatt egy tesztelt programig
  aurela doksi                                         a nyelvi leírás megjelenítése
  aurela doksi <fájl | könyvtár>... [-o <ki.md>]      a modulok nyilvános felülete Markdownban
  aurela fmt [fájl | könyvtár]... [--ellenoriz]       formázás (--ellenoriz: csak jelzi, mi változna)
  aurela frissit [könyvtár]                           az aurela.toml git-függőségeinek újrafeloldása (aurela.lock)
  aurela lsp                                           nyelvi szerver (LSP) a szerkesztőknek, stdio-n
  aurela --verzio                                      a fordító verziója és a natív háttér

Fordítási kapcsolók (build / run):
  --profil <p>     safe | max (alap) | fast | size | debug  (az nxcc profiljai; fast = -ffast-math:
                   FMA és átrendezés, a lebegőpontos eredmény eltérhet, NaN / végtelen nem várható)
  --hordozhato     általános x86-64 szint a pontos CPU helyett (más gépen is fut)
  --vedett[=max]   visszafejtés elleni védelem (szimbólumok eltávolítása stb.)
  --statikus       statikus, musl libc-vel szerkesztett bináris: megosztott könyvtár nélkül fut
                   (initramfs, rendszerprogramok); musl-clang vagy musl-gcc kell hozzá

A natív kódot az nxcc készíti, ha telepítve van; különben clang, az nxcc mintájára
összeállított flag-ekkel.

Környezeti változók: AURELA_CC (natív fordító: nxcc vagy clang), AURELA_PROFIL (alapprofil),
AURELA_STATIKUS_CC (a --statikus fordítója, ha nem a musl-clang / musl-gcc),
AURELA_SZALAK (szálak száma), AURELA_GPU=0 (GPU kikapcsolása), AURELA_DEBUG_ARC=1 (szivárgásszámláló)
)");
}

// ---- segédek ----

static void ki(const string& s) { fwrite(s.data(), 1, s.size(), stdout); }

static void fajl_ir(const fs::path& f, const string& s) {
    std::ofstream out(f, std::ios::binary | std::ios::trunc);
    if (out) out.write(s.data(), (std::streamsize)s.size());
    if (!out) throw StrHiba{cat("nem írható: ", f.string(), ": ", strerror(errno), " (os error ", errno, ")")};
}

// Az .aur fájlok a megadott utakon (könyvtárban rekurzívan, rendezve).
static vector<fs::path> aur_fajlok(const vector<fs::path>& utak) {
    vector<fs::path> res;
    std::function<void(const fs::path&)> bejar = [&](const fs::path& p) {
        if (fs::is_directory(p)) {
            vector<fs::path> elemek;
            std::error_code ec;
            for (fs::directory_iterator it(p, ec); !ec && it != fs::directory_iterator(); it.increment(ec)) elemek.push_back(it->path());
            std::sort(elemek.begin(), elemek.end());
            for (auto& e : elemek) bejar(e);
        } else if (p.extension() == ".aur") res.push_back(p);
    };
    for (auto& u : utak) bejar(u);
    return res;
}

static void doksi_mutat(const string& szoveg) {
    if (isatty(1)) {
        string in = szoveg;
        ProcKimenet o;  // a lapozó a saját terminálunkon fut: stdin-je a cső
        int p[2];
        if (pipe(p) == 0) {
            pid_t pid = fork();
            if (pid == 0) {
                dup2(p[0], 0); close(p[0]); close(p[1]);
                execlp("less", "less", "-R", (char*)nullptr);
                _exit(127);
            }
            if (pid > 0) {
                close(p[0]);
                signal(SIGPIPE, SIG_IGN);
                size_t k = 0;
                while (k < szoveg.size()) { ssize_t w = write(p[1], szoveg.data() + k, szoveg.size() - k); if (w <= 0) break; k += w; }
                close(p[1]);
                int st; waitpid(pid, &st, 0);
                if (WIFEXITED(st) && WEXITSTATUS(st) != 127) return;
            } else { close(p[0]); close(p[1]); }
        }
    }
    ki(szoveg);
}

// A build és run közös fordítási kapcsolói. `true`, ha az `a` ilyen kapcsoló volt.
static bool compile_option(const string& a, const vector<string>& args, size_t& i, Beallitas& b) {
    if (sz_kezdodik(a, "--profil=")) b.profil = profil_parse(a.substr(9));
    else if (a == "--profil") {
        if (i >= args.size()) throw StrHiba{"a '--profil' után add meg a profilt (safe, max, fast, size, debug)"};
        b.profil = profil_parse(args[i++]);
    } else if (a == "--hordozhato") b.hordozhato = true;
    else if (a == "--statikus") b.statikus = true;
    else if (a == "--vedett") b.vedett = "on";
    else if (sz_kezdodik(a, "--vedett=")) {
        string l = a.substr(9);
        if (l != "on" && l != "max") throw StrHiba{cat("ismeretlen védelmi szint: '", l, "' (lehet: on, max)")};
        b.vedett = l;
    } else return false;
    return true;
}

static fs::path single_input(const vector<string>& args) {
    if (args.size() != 1) throw StrHiba{cat("pontosan egy forrásfájlt adj meg\n\n", usage())};
    return args[0];
}

static fs::path with_ext(const fs::path& p, const string& ext) { fs::path q = p; q.replace_extension(ext); return q; }

// ---- parancsok ----

static int build(const vector<string>& args) {
    std::optional<fs::path> input, output;
    bool emit_ll = false, bpf_cel = false, onallo = false;
    Beallitas beallitas;
    size_t i = 0;
    while (i < args.size()) {
        string a = args[i++];
        if (compile_option(a, args, i, beallitas)) continue;
        if (a == "-o") {
            if (i >= args.size()) throw StrHiba{"a '-o' után add meg a kimeneti fájlt"};
            output = fs::path(args[i++]);
        } else if (a == "--emit-ll") emit_ll = true;
        else if (a == "--cel") {
            string v = i < args.size() ? args[i++] : "";
            if (v == "bpf") bpf_cel = true;
            else if (v == "natív" || v == "nativ") bpf_cel = false;
            else if (v == "onallo" || v == "önálló") onallo = true;
            else throw StrHiba{"a '--cel' után: bpf, nativ vagy onallo"};
        } else if (!a.empty() && a[0] == '-') throw StrHiba{cat("ismeretlen kapcsoló: '", a, "'")};
        else {
            if (input) throw StrHiba{"csak egy forrásfájl adható meg"};
            input = fs::path(a);
        }
    }
    if (!input) throw StrHiba{cat("hiányzik a forrásfájl\n\n", usage())};
    if (bpf_cel) {
        fs::path out = output ? *output : with_ext(*input, "bpf.o");
        auto [obj, ir] = compile_bpf_objektum(*input);
        fajl_ir(out, string(obj.begin(), obj.end()));
        if (emit_ll) fajl_ir(with_ext(out, "ll"), ir);
        return 0;
    }
    fs::path out = output ? *output : fs::path(input->stem());
    string ir = compile_to_ir(*input);
    if (onallo) {
        fs::path ll = emit_ll ? with_ext(out, "ll") : temp_dir() / "program.ll";
        try { link_onallo(ir, ll, out); }
        catch (...) { if (!emit_ll) { std::error_code ec; fs::remove_all(ll.parent_path(), ec); } throw; }
        if (!emit_ll) { std::error_code ec; fs::remove_all(ll.parent_path(), ec); }
        return 0;
    }
    if (emit_ll) link(ir, with_ext(out, "ll"), out, beallitas);
    else {
        fs::path dir = temp_dir();
        std::error_code ec;
        try { link(ir, dir / "program.ll", out, beallitas); }
        catch (...) { fs::remove_all(dir, ec); throw; }
        fs::remove_all(dir, ec);
    }
    return 0;
}

// `aurela run <fájl.aur> [argumentumok...]` – az argumentumok a programé.
static int run(const vector<string>& args) {
    Beallitas beallitas;
    size_t i = 0;
    fs::path input;
    while (true) {
        if (i >= args.size()) throw StrHiba{cat("hiányzik a forrásfájl\n\n", usage())};
        string a = args[i++];
        if (compile_option(a, args, i, beallitas)) continue;
        if (!a.empty() && a[0] == '-') throw StrHiba{cat("ismeretlen kapcsoló: '", a, "'")};
        input = a;
        break;
    }
    string ir = compile_to_ir(input);
    fs::path dir = temp_dir();
    fs::path exe = dir / "program";
    std::error_code ec;
    int kod;
    try {
        link(ir, dir / "program.ll", exe, beallitas);
        vector<string> cmd{exe.string()};
        for (; i < args.size(); i++) cmd.push_back(args[i]);
        fflush(stdout);
        string hiba;
        kod = proc_status(cmd, &hiba);
        if (kod == -2) throw StrHiba{cat("nem indítható a program: ", hiba)};
    } catch (...) { fs::remove_all(dir, ec); throw; }
    fs::remove_all(dir, ec);
    return kod < 0 ? 1 : kod;
}

static int test(const vector<string>& args) {
    Beallitas beallitas;
    // a teszteknél a gyors fordítás fontosabb a leggyorsabb kódnál
    if (!getenv("AURELA_PROFIL")) beallitas.profil = Profil::Safe;
    vector<fs::path> celok;
    std::optional<string> szuro;
    size_t i = 0;
    while (i < args.size()) {
        string a = args[i++];
        if (compile_option(a, args, i, beallitas)) continue;
        if (a == "--szuro") {
            if (i >= args.size()) throw StrHiba{"a '--szuro' után add meg a tesztnév részletét"};
            szuro = args[i++];
        } else if (!a.empty() && a[0] == '-') throw StrHiba{cat("ismeretlen kapcsoló: '", a, "'")};
        else celok.push_back(a);
    }
    if (celok.empty()) celok.push_back(".");
    auto r = teszt_futtat(celok, szuro, beallitas);
    return r.hibas == 0 ? 0 : 1;
}

static int api_doksi(const vector<string>& args) {
    vector<fs::path> utak;
    std::optional<fs::path> kimenet;
    for (size_t i = 0; i < args.size(); i++) {
        const string& a = args[i];
        if (a == "-o") {
            if (++i >= args.size()) throw StrHiba{"a '-o' után add meg a kimeneti fájlt"};
            kimenet = fs::path(args[i]);
        } else if (!a.empty() && a[0] == '-') throw StrHiba{cat("ismeretlen kapcsoló: '", a, "'")};
        else utak.push_back(a);
    }
    bool egy_fajl = utak.size() == 1 && fs::is_regular_file(utak[0]);
    string md = "# Modulok\n\n";
    for (auto& f : aur_fajlok(utak)) {
        string resz = doksi_modul(f);
        if (!egy_fajl && resz.find("(nincs nyilvános eleme)") != string::npos) continue;
        md += resz;
    }
    if (kimenet) fajl_ir(*kimenet, md); else ki(md);
    return 0;
}

static int frissit(const vector<string>& args) {
    fs::path dir = ".";
    if (args.size() == 1) {
        dir = args[0];
        if (fs::is_regular_file(dir)) dir = dir.has_parent_path() ? dir.parent_path() : fs::path();
    } else if (args.size() > 1) throw StrHiba{"használat: aurela frissit [könyvtár]"};
    auto utak = fugg_keresesi_utak(dir, true);
    if (utak.empty()) ki("nincs aurela.toml (vagy nincs benne út és függőség)\n");
    else for (auto& u : utak) ki(u.string() + "\n");
    return 0;
}

static int new_project(const vector<string>& args) {
    if (args.size() != 1) throw StrHiba{"használat: aurela uj <projekt>"};
    fs::path dir = args[0];
    std::error_code ec;
    if (fs::exists(dir, ec)) {
        bool ures = fs::is_directory(dir) && fs::directory_iterator(dir, ec) == fs::directory_iterator();
        if (!ures) throw StrHiba{cat("a(z) '", dir.string(), "' már létezik és nem üres")};
    }
    string bin = dir.filename().string();
    if (bin.empty()) bin = "program";
    string main_aur = R"(module main
use io (print)

# A köszöntés szövege.
fn koszontes(nev: string) -> string
    return "Szia, " + nev + "!"

fn main()
    args := io.argumentumok()
    nev := "világ"
    if len(args) > 0
        nev = args[0]
    print(koszontes(nev))

test "köszöntés"
    assert koszontes("Aurela") == "Szia, Aurela!"
)";
    string readme = cat("# ", bin, "\n\nAurela-projekt.\n\n```\naurela run main.aur            # fordítás és futtatás\naurela teszt main.aur          # a test blokkok futtatása\naurela build main.aur -o ", bin, "  # natív bináris\n./", bin, "\n```\n\nBevezető: `aurela bevezeto`; nyelvi leírás: `aurela doksi`\n");
    fs::create_directories(dir, ec);
    if (ec) throw StrHiba{cat("nem hozható létre: ", dir.string(), ": ", ec.message())};
    fajl_ir(dir / "main.aur", main_aur);
    fajl_ir(dir / "README.md", readme);
    fajl_ir(dir / ".gitignore", cat("/", bin, "\n*.ll\n"));
    ki(cat("Létrehozva: ", dir.string(), "/\n"));
    ki(cat("  cd ", dir.string(), "\n  aurela run main.aur\n"));
    return 0;
}

static int fmt(const vector<string>& args) {
    bool ellenoriz = false;
    vector<fs::path> utak;
    for (auto& a : args) {
        if (a == "--ellenoriz") ellenoriz = true;
        else if (!a.empty() && a[0] == '-') throw StrHiba{cat("ismeretlen kapcsoló: '", a, "'")};
        else utak.push_back(a);
    }
    if (utak.empty()) utak.push_back(".");
    int valtozna = 0, hibas = 0, db = 0;
    for (auto& f : aur_fajlok(utak)) {
        db++;
        std::ifstream in(f, std::ios::binary);
        if (!in) throw StrHiba{cat("nem olvasható: ", f.string(), ": ", strerror(errno), " (os error ", errno, ")")};
        std::ostringstream ss;
        ss << in.rdbuf();
        string src = ss.str();
        try {
            string uj = formaz(src);
            if (uj == src) continue;
            valtozna++;
            if (ellenoriz) ki(cat(f.string(), ": nincs formázva\n"));
            else { fajl_ir(f, uj); ki(cat(f.string(), ": formázva\n")); }
        } catch (StrHiba& e) {
            hibas++;
            fflush(stdout);
            fprintf(stderr, "%s: %s\n", f.string().c_str(), e.msg.c_str());
        }
    }
    fflush(stdout);
    fprintf(stderr, "%d fájl: %d %s, %d hibás\n", db, valtozna, ellenoriz ? "formázandó" : "formázva", hibas);
    return hibas > 0 || (ellenoriz && valtozna > 0) ? 1 : 0;
}

static int measure(const vector<string>& args) {
    Beallitas beallitas;
    MerParameterek p;
    size_t i = 0;
    auto ertek = [&](const char* mi) -> string {
        if (i >= args.size()) throw StrHiba{cat("a '", mi, "' után hiányzik az érték")};
        return args[i++];
    };
    while (i < args.size()) {
        string a = args[i++];
        size_t elotte = i;
        if (compile_option(a, args, i, beallitas)) {
            // a másik fordítónak (--fordito) ugyanezek a kapcsolók mennek tovább
            p.kapcsolok.push_back(a);
            if (i > elotte) p.kapcsolok.push_back(args[i - 1]);
            continue;
        }
        if (a == "--ismetles") {
            string v = ertek("--ismetles");
            char* vege = nullptr;
            long n = strtol(v.c_str(), &vege, 10);
            if (v.empty() || *vege || n < 1) throw StrHiba{"az '--ismetles' értéke pozitív egész legyen"};
            p.ismetles = (size_t)n;
        } else if (a == "--ment") p.ment = fs::path(ertek("--ment"));
        else if (a == "--osszevet") p.osszevet = fs::path(ertek("--osszevet"));
        else if (a == "--fordito") p.fordito = ertek("--fordito");
        else if (a == "--cpp") p.cpp = true;
        else if (!a.empty() && a[0] == '-') throw StrHiba{cat("ismeretlen kapcsoló: '", a, "'")};
        else p.celok.push_back(a);
    }
    if (p.celok.empty()) p.celok.push_back("meres");
    mer_futtat(p, beallitas);
    return 0;
}

static int nincs_portolva(const char* nev) {
    throw StrHiba{cat("az 'aurela ", nev, "' parancs a 4.0.0-ban még nincs portolva (a 3.5.0-ban: archive/3.5.0-rust/)")};
}

static int run_cli(const vector<string>& args) {
    if (args.empty()) return repl_futtat(VERSION);
    const string& cmd = args[0];
    vector<string> rest(args.begin() + 1, args.end());
    if (cmd == "build") return build(rest);
    if (cmd == "run") return run(rest);
    if (cmd == "teszt") return test(rest);
    if (cmd == "mer") return measure(rest);
    if (cmd == "ir") { ki(compile_to_ir(single_input(rest))); return 0; }
    if (cmd == "uj") return new_project(rest);
    if (cmd == "doksi" && rest.empty()) { doksi_mutat(string(emb_nyelv_md())); return 0; }
    if (cmd == "bevezeto") { doksi_mutat(string(emb_bevezeto_md())); return 0; }
    if (cmd == "doksi") return api_doksi(rest);
    if (cmd == "fmt") return fmt(rest);
    if (cmd == "frissit") return frissit(rest);
    if (cmd == "lsp") return lsp_futtat();
    if (cmd == "-V" || cmd == "--verzio" || cmd == "--version" || cmd == "verzio") {
        ki(cat("aurela ", VERSION, "\n"));
        ki(cat("natív háttér: ", Hatter::detect().describe(), "\n"));
        return 0;
    }
    if (cmd == "-h" || cmd == "--help" || cmd == "help" || cmd == "sugo") { ki(usage()); return 0; }
    throw StrHiba{cat("ismeretlen parancs: '", cmd, "'\n\n", usage())};
}

int main(int argc, char** argv) {
    vector<string> args(argv + 1, argv + argc);
    int kod;
    try { kod = run_cli(args); }
    catch (StrHiba& e) { fflush(stdout); fprintf(stderr, "%s\n", e.msg.c_str()); kod = 1; }
    fflush(stdout);
    return kod;
}
