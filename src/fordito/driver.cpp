// A fordítási folyamat összefogása (a Rust `driver.rs` portja).
#include "driver.hpp"
#include <algorithm>
#include <cerrno>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <sstream>
#include <unistd.h>
#include "bpf.hpp"
#include "codegen.hpp"
#include "codegen_util.hpp"
#include "embed.hpp"
#include "proc.hpp"
#include "typeck.hpp"

namespace fs = std::filesystem;
using std::string;
using std::vector;

namespace {

// A Rust io::Error szövege operációs rendszer hibánál.
string os_hiba(int e) { return cat(strerror(e), " (os error ", e, ")"); }

void fajl_ir(const fs::path& ut, std::string_view tartalom) {
    std::ofstream f(ut, std::ios::binary | std::ios::trunc);
    if (f) f.write(tartalom.data(), (std::streamsize)tartalom.size());
    if (!f) throw StrHiba{cat("nem írható: ", ut.string(), ": ", os_hiba(errno ? errno : EIO))};
}

bool in_path(const string& prog) {
    const char* p = getenv("PATH");
    if (!p) return false;
    string s = p;
    size_t i = 0;
    while (true) {
        size_t j = s.find(':', i);
        string d = s.substr(i, j == string::npos ? string::npos : j - i);
        std::error_code ec;
        if (fs::is_regular_file(fs::path(d) / prog, ec)) return true;
        if (j == string::npos) break;
        i = j + 1;
    }
    return false;
}

bool vegzodik(const string& s, const char* v) { size_t n = strlen(v); return s.size() >= n && s.compare(s.size() - n, n, v) == 0; }
bool kezdodik(const string& s, const char* v) { return s.compare(0, strlen(v), v) == 0; }

// A futtatókörnyezet forrása rétegenként. A mag és az async réteg minden programba bekerül; a többi csak akkor,
// ha a generált kód hív belőle függvényt.
struct Reteg { const char* nev; std::string_view forras; vector<const char*> jelek; };
vector<Reteg> runtime_reteg_tabla() {
    return {
        {"mag.c", emb_mag_c(), {}},
        {"async.c", emb_async_c(), {}},
        {"io.c", emb_io_c(), {"@aur_io_", "@aur_fajl_", "@aur_rendszer_", "@aur_terminal_"}},
        {"gpu.c", emb_gpu_c(), {"@aur_gpu_"}},
        {"par.c", emb_par_c(), {"@aur_par_"}},
        {"memoria.c", emb_memoria_c(), {"@aur_memoria_"}},
        {"bpf.c", emb_bpf_c(), {"@aur_bpf_"}},
        {"halo.c", emb_halo_c(), {"@aur_halo_"}},
    };
}

// A programhoz szükséges rétegek: a mindig kellők, és amelyeknek egy függvényét a kód hívja
// (a `declare` sorok nem számítanak).
vector<std::pair<string, std::string_view>> runtime_retegek(const string& ir) {
    auto hivott = [&](const char* elotag) {
        size_t i = 0;
        while (i <= ir.size()) {
            size_t j = ir.find('\n', i);
            if (j == string::npos) j = ir.size();
            std::string_view l(ir.data() + i, j - i);
            if (l.compare(0, 7, "declare") != 0 && l.find(elotag) != std::string_view::npos) return true;
            if (j == ir.size()) break;
            i = j + 1;
        }
        return false;
    };
    vector<std::pair<string, std::string_view>> ki;
    for (auto& r : runtime_reteg_tabla()) {
        bool kell = r.jelek.empty();
        for (auto j : r.jelek) if (!kell && hivott(j)) kell = true;
        if (kell) ki.emplace_back(r.nev, r.forras);
    }
    return ki;
}

// Az nxcc profiljainak megfelelő clang-flag-ek (ha az nxcc nincs telepítve).
vector<string> clang_flags(const Beallitas& b) {
    vector<string> f;
    auto add = [&](std::initializer_list<const char*> xs) { for (auto x : xs) f.push_back(x); };
#ifdef __x86_64__
    bool x86 = true;
#else
    bool x86 = false;
#endif
    if (b.hordozhato) { if (x86) add({"-march=x86-64-v2", "-mtune=generic"}); }
    else add({"-march=native", "-mtune=native"});
    bool lto = in_path("ld.lld");
    switch (b.profil) {
        case Profil::Safe: add({"-O2"}); break;
        case Profil::Max: case Profil::Fast:
            add({"-O3", "-fno-plt", "-fno-semantic-interposition"});
            add({"-ffunction-sections", "-fdata-sections", "-Wl,--gc-sections"});
            if (b.profil == Profil::Fast) add({"-ffast-math"});
            if (lto) add({"-flto=thin", "-fuse-ld=lld", "-Wl,-O2"});
            break;
        case Profil::Size:
            add({"-Oz", "-ffunction-sections", "-fdata-sections", "-Wl,--gc-sections", "-s"});
            if (lto) add({"-flto=thin", "-fuse-ld=lld"});
            break;
        case Profil::Debug: add({"-O0", "-g3", "-fno-omit-frame-pointer", "-fsanitize=address,undefined"}); break;
    }
    if (b.vedett && b.profil != Profil::Debug) add({"-s", "-fvisibility=hidden", "-Wl,--build-id=none"});
    return f;
}

// Az extern deklarációk könyvtárai (a generált IR `; aurela-konyvtar: név` soraiból): `-l<név>`.
vector<string> kulso_konyvtarak(const string& ir) {
    vector<string> ki;
    size_t i = 0;
    while (i < ir.size() && ir[i] == ';') {
        size_t j = ir.find('\n', i);
        if (j == string::npos) j = ir.size();
        string l = ir.substr(i, j - i);
        const string pre = "; aurela-konyvtar: ";
        if (kezdodik(l, pre.c_str())) {
            string k = l.substr(pre.size());
            size_t a = k.find_first_not_of(" \t\r"), z = k.find_last_not_of(" \t\r");
            ki.push_back("-l" + (a == string::npos ? string() : k.substr(a, z - a + 1)));
        }
        i = j + 1;
    }
    return ki;
}

vector<string> kulso_konyvtarak_ir(const fs::path& ll_path) {
    std::ifstream f(ll_path, std::ios::binary);
    std::ostringstream ss;
    ss << f.rdbuf();
    return kulso_konyvtarak(ss.str());
}

struct StatikusCc { bool gcc; string cc; };

// `AURELA_STATIKUS_CC`, ha meg van adva; különben `musl-clang`, majd `musl-gcc` a PATH-ból.
StatikusCc statikus_cc() {
    if (const char* cc = getenv("AURELA_STATIKUS_CC")) {
        string s = cc;
        if (s.find_first_not_of(" \t\r\n") != string::npos) return {vegzodik(fs::path(s).filename().string(), "gcc"), s};
    }
    if (in_path("musl-clang")) return {false, "musl-clang"};
    if (in_path("musl-gcc")) return {true, "musl-gcc"};
    throw StrHiba{"a '--statikus' fordításhoz a musl libc kell, de sem a 'musl-clang', sem a 'musl-gcc' nincs telepítve (a disztribúció 'musl' csomagja tartalmazza); más statikus fordító az AURELA_STATIKUS_CC környezeti változóval adható meg"};
}

// A statikus fordítás flag-jei: optimalizálás a profil szerint, LTO és nxcc nélkül.
vector<string> statikus_flags(const Beallitas& b, bool gcc) {
    vector<string> f;
    switch (b.profil) {
        case Profil::Safe: f.push_back("-O2"); break;
        case Profil::Max: f.push_back("-O3"); break;
        case Profil::Fast: f.push_back("-O3"); f.push_back("-ffast-math"); break;
        case Profil::Size: f.push_back(gcc ? "-Os" : "-Oz"); break;
        case Profil::Debug: throw StrHiba{"a '--statikus' nem használható a debug profillal (az AddressSanitizer megosztott könyvtárat igényel)"};
    }
    if (b.hordozhato) {
#ifdef __x86_64__
        f.push_back("-march=x86-64-v2"); f.push_back("-mtune=generic");
#endif
    } else { f.push_back("-march=native"); f.push_back("-mtune=native"); }
    f.push_back("-ffunction-sections"); f.push_back("-fdata-sections");
    return f;
}

// A hiányzó szimbólum nyelvi neve (az önálló mód hibaüzenetéhez).
string onallo_kepesseg(const string& sym) {
    static const vector<std::pair<const char*, const char*>> elotagok = {
        {"aur_task_", "async (async fn, await, feladat)"}, {"aur_await", "async (async fn, await, feladat)"},
        {"aur_spawn", "async (async fn, await, feladat)"}, {"aur_ido_", "az ido modul"}, {"aur_csatorna", "csatorna"},
        {"aur_fajl_", "a fajl modul"}, {"aur_io_", "az io modul (az io.print-en kívül)"}, {"aur_rendszer_", "a rendszer modul"},
        {"aur_terminal_", "a terminal modul"}, {"aur_halo_", "a halo modul"}, {"aur_gpu_", "a gpu modul"},
        {"aur_bpf_", "a bpf modul"}, {"aur_memoria_", "a memoria modul"},
    };
    for (auto& [e, nev] : elotagok) if (kezdodik(sym, e)) return nev;
    if (sym == "sin" || sym == "cos" || sym == "tan" || sym == "log" || sym == "exp" || sym == "pow")
        return "math.sin, cos, tan, ln, exp, hatvany (nincs libm)";
    return "'" + sym + "'";
}

// Egy fordítóparancs futtatása; hibánál a fordító kimenetével.
void futtat_cc(const vector<string>& args, const string& cc_name, const string& cwd) {
    ProcKimenet o = proc_futtat(args, nullptr, &cwd);
    if (!o.indult) throw StrHiba{cat("nem indítható a(z) '", cc_name, "' (telepítve van a clang / nxcc?): ", os_hiba(o.errno_kod))};
    if (o.kod != 0) {
        string kimenet = o.out + o.err;
        // egy extern "x" könyvtár hiányzik: ez nem a fordító hibája (GNU ld és lld szövege)
        size_t p = string::npos;
        for (const char* minta : {"cannot find -l", "unable to find library -l"}) {
            size_t q = kimenet.find(minta);
            if (q != string::npos) { p = q + strlen(minta); break; }
        }
        if (p != string::npos) {
            string nev;
            for (size_t i = p; i < kimenet.size(); ) {
                // Rust `char::is_whitespace` + ':' – a bájtok szintjén elég az ASCII-szóköz
                unsigned char c = kimenet[i];
                if (c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\v' || c == '\f' || c == ':') break;
                nev += (char)c; i++;
            }
            throw StrHiba{cat("a(z) '", nev, "' C-könyvtár nem található a szerkesztéshez (extern \"", nev, "\"): telepítsd a fejlesztői csomagját; --statikus fordításhoz a musl-lal fordított statikus változata (lib", nev, ".a) kell")};
        }
        throw StrHiba{cat("a(z) '", cc_name, "' hibával leállt (ez a fordító hibája, kérlek jelezd):\n", o.out, o.err)};
    }
}

// Statikus bináris: a futtatókörnyezet saját kontextusváltóval fordul (a musl-ben nincs ucontext), a szerkesztés `-static`.
void link_statikus(const fs::path& ll_path, const vector<fs::path>& rt_paths, const fs::path& tmp_out, const fs::path& work, const Beallitas& b) {
    statikus_flags(b, false);  // a profil ellenőrzése, mielőtt fordítót keresünk
    StatikusCc cc = statikus_cc();
    fs::path program = ll_path;
    if (cc.gcc) {
        // az IR-ből tárgykód: ez nem függ a libc-től
        fs::path obj = work / "program.o";
        string clang = Hatter::detect().spirv_cc();
        vector<string> c{clang};
        for (auto& x : statikus_flags(b, false)) c.push_back(x);
        c.insert(c.end(), {"-Wno-override-module", "-c", ll_path.string(), "-o", obj.string()});
        futtat_cc(c, clang, work.string());
        program = obj;
    }
    vector<string> cmd{cc.cc};
    for (auto& x : statikus_flags(b, cc.gcc)) cmd.push_back(x);
    cmd.insert(cmd.end(), {"-static", "-pthread", "-DAUR_STATIKUS", "-DAUR_SAJAT_KONTEXTUS", "-Wl,--gc-sections"});
    if (!cc.gcc) cmd.push_back("-Wno-override-module");
    if (b.vedett || b.profil == Profil::Size) cmd.push_back("-s");
    cmd.push_back(program.string());
    for (auto& r : rt_paths) cmd.push_back(r.string());
    for (auto& k : kulso_konyvtarak_ir(ll_path)) cmd.push_back(k);
    cmd.insert(cmd.end(), {"-lm", "-o", tmp_out.string()});
    futtat_cc(cmd, cc.cc, work.string());
}

// `--profil fast` = -ffast-math: az .ll bemenetnél a fordító kapcsolója nem hat a már meglévő utasításokra,
// ezért a `fast` jelzőt maguk a lebegőpontos műveletek kapják.
string fp_osszevonas(string ir) {
    for (const char* op : {"fmul", "fadd", "fsub", "fdiv"}) {
        string mit = cat(" = ", op, " double "), mire = cat(" = ", op, " fast double ");
        string ki;
        size_t i = 0;
        while (true) {
            size_t j = ir.find(mit, i);
            if (j == string::npos) { ki.append(ir, i, string::npos); break; }
            ki.append(ir, i, j - i);
            ki += mire;
            i = j + mit.size();
        }
        ir = std::move(ki);
    }
    return ir;
}

// A GPU-modul (LLVM IR) fordítása SPIR-V binárissá a clang SPIR-V backendjével.
vector<uint8_t> compile_spirv(const string& ir) {
    fs::path dir = temp_dir();
    fs::path ll = dir / cat("gpu-", getpid(), ".ll");
    fs::path spv = dir / cat("gpu-", getpid(), ".spv");
    fajl_ir(ll, ir);
    string cc = Hatter::detect().spirv_cc();
    ProcKimenet o = proc_futtat({cc, "--target=spirv64-unknown-unknown", "-O2", "-c", "-x", "ir", ll.string(), "-o", spv.string()});
    string hiba;
    vector<uint8_t> ki;
    if (!o.indult) hiba = cat("nem indítható a(z) '", cc, "': ", os_hiba(o.errno_kod));
    else if (o.kod == 0) {
        std::ifstream f(spv, std::ios::binary);
        if (!f) hiba = cat("nem olvasható: ", spv.string(), ": ", os_hiba(errno));
        else { std::ostringstream ss; ss << f.rdbuf(); string s = ss.str(); ki.assign(s.begin(), s.end()); }
    } else hiba = cat("a GPU-kód (SPIR-V) fordítása nem sikerült (ez a fordító hibája, kérlek jelezd):\n", o.err);
    // hibakereséshez: AURELA_GPU_IR=<könyvtár> megtartja a GPU-ra szánt IR-t
    if (const char* hova = getenv("AURELA_GPU_IR")) { std::error_code ec; fs::copy_file(ll, fs::path(hova) / "gpu.ll", fs::copy_options::overwrite_existing, ec); }
    std::error_code ec;
    fs::remove(ll, ec); fs::remove(spv, ec);
    if (!hiba.empty()) throw StrHiba{hiba};
    return ki;
}

// A SPIR-V bináris beágyazása a CPU-modulba.
string embed_spirv(const vector<uint8_t>& spirv) {
    string bytes;
    bytes.reserve(spirv.size() * 3);
    for (uint8_t b : spirv) { char buf[8]; snprintf(buf, sizeof buf, "\\%02X", b); bytes += buf; }
    return cat("\n@aur.gpu.spirv = private constant [", spirv.size(), " x i8] c\"", bytes, "\"\n@aur.gpu.spirv.len = private constant i64 ", spirv.size(), "\n");
}

// A BPF-modul (LLVM IR) fordítása BPF-objektummá (ELF) a clang BPF-hátterével. A v3 utasításkészlet (Linux 5.1+).
vector<uint8_t> compile_bpf(const string& ir) {
    fs::path dir = temp_dir();
    fs::path ll = dir / cat("bpf-", getpid(), ".ll");
    fs::path obj = dir / cat("bpf-", getpid(), ".o");
    fajl_ir(ll, ir);
    string cc = Hatter::detect().spirv_cc();
    ProcKimenet o = proc_futtat({cc, "--target=bpf", "-mcpu=v3", "-O2", "-g", "-c", "-x", "ir", ll.string(), "-o", obj.string()});
    string hiba;
    vector<uint8_t> ki;
    if (!o.indult) hiba = cat("nem indítható a(z) '", cc, "': ", os_hiba(o.errno_kod));
    else if (o.kod == 0) {
        std::ifstream f(obj, std::ios::binary);
        if (!f) hiba = cat("nem olvasható: ", obj.string(), ": ", os_hiba(errno));
        else { std::ostringstream ss; ss << f.rdbuf(); string s = ss.str(); ki.assign(s.begin(), s.end()); }
    } else hiba = cat("a BPF-kód fordítása nem sikerült (ez a fordító hibája, kérlek jelezd):\n", o.err);
    // hibakereséshez: AURELA_BPF_IR=<könyvtár> megtartja az IR-t és az objektumot
    if (const char* hova = getenv("AURELA_BPF_IR")) {
        std::error_code ec;
        fs::copy_file(ll, fs::path(hova) / "bpf.ll", fs::copy_options::overwrite_existing, ec);
        fs::copy_file(obj, fs::path(hova) / "bpf.o", fs::copy_options::overwrite_existing, ec);
    }
    std::error_code ec;
    fs::remove(ll, ec); fs::remove(obj, ec);
    if (!hiba.empty()) throw StrHiba{hiba};
    return ki;
}

}  // namespace

// ---- nyilvános felület ----

Profil profil_parse(const string& s) {
    if (s == "safe" || s == "biztonsagos") return Profil::Safe;
    if (s == "max") return Profil::Max;
    if (s == "fast" || s == "gyors") return Profil::Fast;
    if (s == "size" || s == "kicsi") return Profil::Size;
    if (s == "debug" || s == "hibakereses") return Profil::Debug;
    throw StrHiba{cat("ismeretlen profil: '", s, "' (lehet: safe, max, fast, size, debug)")};
}

const char* profil_nev(Profil p) {
    switch (p) {
        case Profil::Safe: return "safe";
        case Profil::Max: return "max";
        case Profil::Fast: return "fast";
        case Profil::Size: return "size";
        case Profil::Debug: return "debug";
    }
    return "max";
}

Beallitas::Beallitas() {
    if (const char* p = getenv("AURELA_PROFIL")) {
        try { profil = profil_parse(p); } catch (StrHiba&) { profil = Profil::Max; }
    }
}

// `AURELA_CC`, ha meg van adva; különben az nxcc, ha van a PATH-ban; különben clang.
Hatter Hatter::detect() {
    if (const char* cc = getenv("AURELA_CC")) return {kezdodik(fs::path(cc).filename().string(), "nxcc"), cc};
    if (in_path("nxcc")) return {true, "nxcc"};
    return {false, "clang"};
}

string Hatter::describe() const {
    if (nxcc) return cat("nxcc (", cc, ")");
    return cat(cc, " (beépített, nxcc-mintájú flag-ek)");
}

string Hatter::spirv_cc() const { return nxcc ? "clang" : cc; }

fs::path temp_dir() {
    fs::path dir = fs::temp_directory_path() / cat("aurela-", getpid());
    std::error_code ec;
    fs::create_directories(dir, ec);
    if (ec) throw StrHiba{cat("nem hozható létre: ", dir.string(), ": ", ec.message())};
    return dir;
}

string compile_to_ir(const fs::path& entry) {
    auto modules = load(entry);
    return compile_modules(modules, entry);
}

// A már betöltött modulok (függőségi sorrendben, a belépő az utolsó) lefordítása LLVM IR-ré.
string compile_modules(const vector<SourceModule>& modules, const fs::path& entry) {
    TProgram program;
    try { program = check(modules); }
    catch (ModuleError& e) { throw StrHiba{modules[e.module].render_error(e.err)}; }
    string name = entry.filename().string();
    Generated generated = generate(program, name);
    string ir = generated.cpu;
    if (generated.gpu) {
        auto spirv = compile_spirv(*generated.gpu);
        ir += embed_spirv(spirv);
    }
    if (!program.bpf_programok.empty()) {
        auto obj = compile_bpf(bpf_emit(program));
        Objektum o = bpf_objektum(obj, program.bpf_programok.size());
        ir += bpf_tabla_ir(program, o);
    }
    return ir;
}

std::pair<vector<uint8_t>, string> compile_bpf_objektum(const fs::path& entry) {
    auto modules = load(entry);
    TProgram program;
    try { program = check_cel(modules, false); }
    catch (ModuleError& e) { throw StrHiba{modules[e.module].render_error(e.err)}; }
    if (program.bpf_programok.empty()) throw StrHiba{"nincs BPF-program (@bpf(\"…\") jelölésű függvény) a forrásban"};
    string ir = bpf_emit(program);
    auto obj = compile_bpf(ir);
    // az objektum szerkezetének ellenőrzése (ugyanaz, amit a beágyazás is elvár)
    bpf_objektum(obj, program.bpf_programok.size());
    return {std::move(obj), std::move(ir)};
}

// Önálló mód (kísérleti, `--cel onallo`): a program libc nélkül, csak a mag réteggel és a `onallo.c`-vel szerkesztve.
void link_onallo(const string& ir, const fs::path& ll_path, const fs::path& out) {
    if (!kulso_konyvtarak(ir).empty()) throw StrHiba{"önálló módban (--cel onallo) nem használható C-könyvtár (extern)"};
    fs::path work = temp_dir();
    auto vege = [&] { std::error_code ec; fs::remove_all(work, ec); };
    try {
        fajl_ir(work / "aurela_rt.h", emb_runtime_h());
        fajl_ir(work / "mag.c", emb_mag_c());
        fajl_ir(work / "onallo.c", emb_onallo_c());
        fajl_ir(ll_path, ir);
        string cc = Hatter::detect().spirv_cc();
        vector<string> cmd{cc, "-O2", "-static", "-nostdlib", "-fno-pic", "-no-pie", "-fno-stack-protector",
                           // egy szál van: a szálhoz kötött változó (TLS) sima statikus lesz
                           "-D__thread=", "-DAUR_ONALLO", "-ffunction-sections", "-fdata-sections", "-Wl,--gc-sections",
                           "-Wno-override-module", "-w", "-s", ll_path.string(), (work / "mag.c").string(), (work / "onallo.c").string(),
                           "-o", out.string()};
        string wd = work.string();
        ProcKimenet o = proc_futtat(cmd, nullptr, &wd);
        if (!o.indult) throw StrHiba{cat("nem indítható a(z) '", cc, "': ", os_hiba(o.errno_kod))};
        if (o.kod == 0) { vege(); return; }
        // GNU ld: undefined reference to `x'; lld: undefined symbol: x
        vector<string> hianyzo;
        std::istringstream ss(o.err);
        string sor;
        while (std::getline(ss, sor)) {
            std::optional<string> nev;
            size_t p = sor.find("undefined reference to `");
            if (p != string::npos) {
                string r = sor.substr(p + strlen("undefined reference to `"));
                while (!r.empty() && r.back() == '\'') r.pop_back();
                nev = r;
            } else if ((p = sor.find("undefined symbol: ")) != string::npos) {
                string r = sor.substr(p + strlen("undefined symbol: "));
                size_t a = r.find_first_not_of(" \t\r"), z = r.find_last_not_of(" \t\r");
                nev = a == string::npos ? string() : r.substr(a, z - a + 1);
            }
            if (nev) {
                string k = onallo_kepesseg(*nev);
                if (std::find(hianyzo.begin(), hianyzo.end(), k) == hianyzo.end()) hianyzo.push_back(k);
            }
        }
        if (hianyzo.empty()) throw StrHiba{cat("a(z) '", cc, "' hibával leállt (ez a fordító hibája, kérlek jelezd):\n", o.err)};
        string lista;
        for (size_t i = 0; i < hianyzo.size(); i++) { if (i) lista += "; "; lista += hianyzo[i]; }
        throw StrHiba{cat("önálló módban (--cel onallo, kísérleti) nem használható: ", lista, "\n  (elérhető: a mag – szám, szöveg, lista, szótár, rekord, felsorolt típus, hibakezelés – és az io.print)")};
    } catch (...) { vege(); throw; }
}

// Az IR-t a `ll_path` fájlba írja, majd a futtatókörnyezettel együtt natív binárissá fordítja – az nxcc-vel,
// vagy annak hiányában clang-gal az nxcc mintájára.
void link(const string& ir_in, const fs::path& ll_path_in, const fs::path& out, const Beallitas& b) {
    string osszevont;
    const string* irp = &ir_in;
    if (b.profil == Profil::Fast) { osszevont = fp_osszevonas(ir_in); irp = &osszevont; }
    const string& ir = *irp;
    fajl_ir(ll_path_in, ir);
    // külön munkakönyvtár: az nxcc ide teszi a köztes fájljait (.nxcc/), és innen másoljuk a kész binárist a helyére
    std::error_code ec;
    fs::path ll_path = fs::canonical(ll_path_in, ec);
    if (ec) ll_path = ll_path_in;
    fs::path work = fs::temp_directory_path() / cat("aurela-link-", getpid());
    fs::create_directories(work, ec);
    if (ec) throw StrHiba{cat("nem hozható létre: ", work.string(), ": ", ec.message())};
    fs::path tmp_out = work / "program";
    auto vege = [&] { std::error_code e2; fs::remove_all(work, e2); };
    try {
        fajl_ir(work / "aurela_rt.h", emb_runtime_h());
        vector<fs::path> rt_paths;
        for (auto& [nev, forras] : runtime_retegek(ir)) {
            fajl_ir(work / nev, forras);
            rt_paths.push_back(work / nev);
        }
        if (b.statikus) link_statikus(ll_path, rt_paths, tmp_out, work, b);
        else {
            Hatter hatter = Hatter::detect();
            vector<string> cmd{hatter.cc};
            if (hatter.nxcc) {
                cmd.push_back(cat("--nx-profile=", profil_nev(b.profil)));
                if (b.hordozhato) cmd.push_back("--nx-portable");
                if (b.vedett) cmd.push_back("--nx-harden=" + *b.vedett);
            } else {
                for (auto& x : clang_flags(b)) cmd.push_back(x);
            }
            // a kiterjesztés (.ll / .c) mondja meg a fájl nyelvét
            cmd.push_back("-pthread"); cmd.push_back("-Wno-override-module");
            cmd.push_back(ll_path.string());
            for (auto& r : rt_paths) cmd.push_back(r.string());
            cmd.push_back("-lm"); cmd.push_back("-o"); cmd.push_back(tmp_out.string());
            for (auto& k : kulso_konyvtarak(ir)) cmd.push_back(k);
            futtat_cc(cmd, hatter.cc, work.string());
        }
        std::error_code e3;
        fs::rename(tmp_out, out, e3);
        if (e3) {
            fs::copy_file(tmp_out, out, fs::copy_options::overwrite_existing, e3);
            if (e3) throw StrHiba{cat("nem írható: ", out.string(), ": ", e3.message())};
        }
    } catch (...) { vege(); throw; }
    vege();
}
