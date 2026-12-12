// Típusellenőrző, 1. rész: táblázatok, a modulszintű feldolgozás (Checker), importok, típusfeloldás,
// generikus példányosítás, a belépési pont.
#include <algorithm>
#include <cmath>
#include "gpu.hpp"
#include "typeck_int.hpp"

using V = vector<Ty>;
using R = RendszerFn;

// ---- beépített függvények táblázata ----

// Rendszerfüggvények táblázata: (modul, név) → (futtatókörnyezeti függvény, paraméterek, eredmény).
optional<RendszerFn> rendszer_fn(const string& module, const string& name) {
    auto s = [] { return Ty::Str(); };
    auto hiba = [](Ty t) { return Ty::hibas(std::move(t)); };
    auto semmi = [] { return Ty::hibas(Ty::Void()); };
    // terminál: munkakezelés, nyers mód, billentyűnkénti olvasás (sorszerkesztőhöz)
    if (module == "terminal" && name == "e") return R{"terminal_e", V{}, Ty::Bool()};
    if (module == "terminal" && name == "atvesz") return R{"terminal_atvesz", V{}, semmi()};
    if (module == "terminal" && name == "visszaad") return R{"terminal_visszaad", V{}, Ty::Void()};
    if (module == "terminal" && name == "nyers") return R{"terminal_nyers", V{Ty::Bool()}, semmi()};
    if (module == "terminal" && name == "billentyu") return R{"terminal_billentyu", V{}, Ty::Task((s()))};
    if (module == "terminal" && name == "oszlopok") return R{"terminal_oszlopok", V{}, Ty::Int()};
    if (module == "terminal" && name == "sorok") return R{"terminal_sorok", V{}, Ty::Int()};
    if (module == "terminal" && name == "tty_bemenet") return R{"terminal_tty_bemenet", V{}, semmi()};
    // pszeudoterminál: egy program saját terminálon (a gorgeto és hasonló terminálprogramokhoz)
    if (module == "terminal" && name == "pty_indit") return R{"terminal_pty_indit", V{s(), Ty::List((s()))}, hiba(Ty::Int())};
    if (module == "terminal" && name == "pty_pid") return R{"terminal_pty_pid", V{Ty::Int()}, Ty::Int()};
    if (module == "terminal" && name == "pty_olvas") return R{"terminal_pty_olvas", V{Ty::Int(), Ty::Int()}, hiba(Ty::Bajtok())};
    if (module == "terminal" && name == "pty_ir") return R{"terminal_pty_ir", V{Ty::Int(), Ty::Bajtok()}, semmi()};
    if (module == "terminal" && name == "pty_meret") return R{"terminal_pty_meret", V{Ty::Int(), Ty::Int(), Ty::Int()}, Ty::Void()};
    // csővezetékek és munkák (folyamatcsoportok)
    if (module == "rendszer" && name == "csovezetek") { auto parancsok = []{ return Ty::List(Ty::List(Ty::Str())); }; return R{"rendszer_csovezetek", V{parancsok(), parancsok(), Ty::Bool()}, hiba(Ty::List(Ty::Int()))}; }
    if (module == "rendszer" && name == "munka_folytat") return R{"rendszer_munka_folytat", V{Ty::Int(), Ty::Bool()}, hiba(Ty::List(Ty::Int()))};
    if (module == "rendszer" && name == "munka_allapot") return R{"rendszer_munka_allapot", V{Ty::Int()}, Ty::List((Ty::Int()))};
    if (module == "rendszer" && name == "szulo") return R{"rendszer_szulo", V{}, Ty::Int()};
    // jelzések
    if (module == "rendszer" && name == "jelzes") return R{"rendszer_jelzes", V{Ty::List((Ty::Int()))}, Ty::Task((Ty::Int()))};
    if (module == "rendszer" && name == "jelzes_kuld") return R{"rendszer_jelzes_kuld", V{Ty::Int(), Ty::Int()}, semmi()};
    if (module == "rendszer" && name == "jelzes_csoportnak") return R{"rendszer_jelzes_csoportnak", V{Ty::Int(), Ty::Int()}, semmi()};
    if (module == "rendszer" && name == "jelzes_mindenkinek") return R{"rendszer_jelzes_mindenkinek", V{Ty::Int()}, semmi()};
    if (module == "rendszer" && name == "jelzes_figyelmen_kivul") return R{"rendszer_jelzes_figyelmen_kivul", V{Ty::Int()}, semmi()};
    if (module == "rendszer" && name == "jelzes_alap") return R{"rendszer_jelzes_alap", V{Ty::Int()}, semmi()};
    if (module == "rendszer" && name == "jelzes_neve") return R{"rendszer_jelzes_neve", V{Ty::Int()}, s()};
    if (module == "rendszer" && name == "ctrl_alt_del_jelzes") return R{"rendszer_ctrl_alt_del_jelzes", V{}, semmi()};
    if (module == "rendszer" && name == "kornyezet_nevek") return R{"rendszer_kornyezet_nevek", V{}, Ty::List((s()))};
    if (module == "rendszer" && name == "kornyezet_torol") return R{"rendszer_kornyezet_torol", V{s()}, semmi()};
    if (module == "fajl" && name == "futtathato") return R{"fajl_futtathato", V{s()}, Ty::Bool()};
    // fájlinformáció és -tulajdonságok (az alapeszközökhöz)
    if (module == "fajl" && name == "info") return R{"fajl_info", V{s()}, hiba(Ty::List((Ty::Int())))};
    if (module == "fajl" && name == "hivatkozas_celja") return R{"fajl_hivatkozas_celja", V{s()}, hiba(s())};
    if (module == "fajl" && name == "idobelyeg") return R{"fajl_idobelyeg", V{s(), Ty::Int()}, semmi()};
    if (module == "fajl" && name == "tulajdonos") return R{"fajl_tulajdonos", V{s(), Ty::Int(), Ty::Int()}, semmi()};
    if (module == "rendszer" && name == "fajlrendszer") return R{"rendszer_fajlrendszer", V{s()}, hiba(Ty::List((Ty::Int())))};
    if (module == "ido" && name == "unix") return R{"rendszer_ido_unix", V{}, Ty::Int()};
    if (module == "ido" && name == "mikro") return R{"rendszer_ido_mikro", V{}, Ty::Int()};
    if (module == "rendszer" && name == "gyerek_cpu") return R{"rendszer_gyerek_cpu", V{}, Ty::List((Ty::Int()))};
    if (module == "io" && name == "program_neve") return R{"io_program_neve", V{}, s()};
    // nyers memória (csak unsafe module-ban: a `use memoria` ott engedélyezett)
    if (module == "memoria" && name == "foglal") return R{"memoria_foglal", V{Ty::Int()}, Ty::Mutato()};
    if (module == "memoria" && name == "felszabadit") return R{"memoria_felszabadit", V{Ty::Mutato()}, Ty::Void()};
    if (module == "memoria" && name == "null") return R{"memoria_null", V{}, Ty::Mutato()};
    if (module == "memoria" && name == "eltol") return R{"memoria_eltol", V{Ty::Mutato(), Ty::Int()}, Ty::Mutato()};
    if (module == "memoria" && name == "olvas_bajtok") return R{"memoria_olvas_bajtok", V{Ty::Mutato(), Ty::Int()}, Ty::Bajtok()};
    if (module == "memoria" && name == "ir_bajtok") return R{"memoria_ir_bajtok", V{Ty::Mutato(), Ty::Bajtok()}, Ty::Void()};
    if (module == "memoria" && name == "szoveg") return R{"memoria_szoveg", V{Ty::Mutato()}, s()};
    if (module == "memoria" && name == "szovegbol") return R{"memoria_szovegbol", V{s()}, Ty::Mutato()};
    if (module == "memoria" && name == "olvas_u8") return R{"memoria_olvas_u8", V{Ty::Mutato()}, Ty::Fixed(FixInt{8, false})};
    if (module == "memoria" && name == "olvas_i32") return R{"memoria_olvas_i32", V{Ty::Mutato()}, Ty::Fixed(FixInt{32, true})};
    if (module == "memoria" && name == "olvas_u32") return R{"memoria_olvas_u32", V{Ty::Mutato()}, Ty::Fixed(FixInt{32, false})};
    if (module == "memoria" && name == "olvas_u64") return R{"memoria_olvas_u64", V{Ty::Mutato()}, Ty::Fixed(FixInt{64, false})};
    if (module == "memoria" && name == "olvas_int") return R{"memoria_olvas_int", V{Ty::Mutato()}, Ty::Int()};
    if (module == "memoria" && name == "olvas_mutato") return R{"memoria_olvas_mutato", V{Ty::Mutato()}, Ty::Mutato()};
    if (module == "memoria" && name == "ir_u8") return R{"memoria_ir_u8", V{Ty::Mutato(), Ty::Fixed(FixInt{8, false})}, Ty::Void()};
    if (module == "memoria" && name == "ir_i32") return R{"memoria_ir_i32", V{Ty::Mutato(), Ty::Fixed(FixInt{32, true})}, Ty::Void()};
    if (module == "memoria" && name == "ir_u32") return R{"memoria_ir_u32", V{Ty::Mutato(), Ty::Fixed(FixInt{32, false})}, Ty::Void()};
    if (module == "memoria" && name == "ir_u64") return R{"memoria_ir_u64", V{Ty::Mutato(), Ty::Fixed(FixInt{64, false})}, Ty::Void()};
    if (module == "memoria" && name == "ir_int") return R{"memoria_ir_int", V{Ty::Mutato(), Ty::Int()}, Ty::Void()};
    if (module == "memoria" && name == "ir_mutato") return R{"memoria_ir_mutato", V{Ty::Mutato(), Ty::Mutato()}, Ty::Void()};
    // nyers (bájtsoros) be- és kimenet
    if (module == "fajl" && name == "olvas_nyers") return R{"fajl_olvas_nyers", V{s()}, Ty::Task((hiba(Ty::Bajtok())))};
    if (module == "fajl" && name == "ir_nyers") return R{"fajl_ir_nyers", V{s(), Ty::Bajtok()}, Ty::Task((semmi()))};
    if (module == "io" && name == "olvas_nyers") return R{"io_olvas_nyers", V{}, Ty::Task((Ty::Bajtok()))};
    if (module == "io" && name == "ir_nyers") return R{"io_ir_nyers", V{Ty::Bajtok()}, Ty::Void()};
    // kiírás sortörés nélkül (prompt, folyamatjelző); a kimenet azonnal megjelenik
    if (module == "io" && name == "kiir") return R{"io_kiir", V{s()}, Ty::Void()};
    // egy sor a szabványos hibakimenetre (a héj és az eszközök hibaüzenetei)
    if (module == "io" && name == "hibat_ir") return R{"io_hibat_ir", V{s()}, Ty::Void()};
    // fájlrendszer és csatolás
    if (module == "rendszer" && name == "csatol") return R{"rendszer_csatol", V{s(), s(), s(), s()}, semmi()};
    if (module == "rendszer" && name == "lecsatol") return R{"rendszer_lecsatol", V{s()}, semmi()};
    // a gép leállítása (csak PID 1-ként, vagy CAP_SYS_BOOT joggal)
    if (module == "rendszer" && name == "kikapcsol") return R{"rendszer_kikapcsol", V{}, semmi()};
    if (module == "rendszer" && name == "ujraindit") return R{"rendszer_ujraindit", V{}, semmi()};
    // folyamatok
    if (module == "rendszer" && name == "begyujt") return R{"rendszer_begyujt", V{}, Ty::List((Ty::Int()))};
    if (module == "rendszer" && name == "pid") return R{"rendszer_pid", V{}, Ty::Int()};
    if (module == "rendszer" && name == "felhasznalo") return R{"rendszer_felhasznalo", V{}, Ty::Int()};
    // környezet
    if (module == "rendszer" && name == "kornyezet") return R{"rendszer_kornyezet", V{s()}, s()};
    if (module == "rendszer" && name == "kornyezet_beallit") return R{"rendszer_kornyezet_beallit", V{s(), s()}, semmi()};
    if (module == "rendszer" && name == "gepnev") return R{"rendszer_gepnev", V{}, s()};
    if (module == "rendszer" && name == "gepnev_beallit") return R{"rendszer_gepnev_beallit", V{s()}, semmi()};
    if (module == "rendszer" && name == "munkakonyvtar") return R{"rendszer_munkakonyvtar", V{}, s()};
    if (module == "rendszer" && name == "konyvtarba") return R{"rendszer_konyvtarba", V{s()}, semmi()};
    // könyvtárak és fájlok
    if (module == "fajl" && name == "lista") return R{"fajl_lista", V{s()}, hiba(Ty::List((Ty::Str())))};
    if (module == "fajl" && name == "konyvtar_e") return R{"fajl_konyvtar_e", V{s()}, Ty::Bool()};
    if (module == "fajl" && name == "uj_konyvtar") return R{"fajl_uj_konyvtar", V{s()}, semmi()};
    if (module == "fajl" && name == "torol") return R{"fajl_torol", V{s()}, semmi()};
    if (module == "fajl" && name == "atnevez") return R{"fajl_atnevez", V{s(), s()}, semmi()};
    if (module == "fajl" && name == "jogok") return R{"fajl_jogok", V{s(), Ty::Int()}, semmi()};
    if (module == "fajl" && name == "hivatkozas") return R{"fajl_hivatkozas", V{s(), s()}, semmi()};
    if (module == "rendszer" && name == "modul_betolt") return R{"rendszer_modul_betolt", V{s(), s()}, semmi()};
    if (module == "rendszer" && name == "veletlen_bajtok") return R{"rendszer_veletlen_bajtok", V{Ty::Int()}, Ty::Bajtok()};
    if (module == "rendszer" && name == "var_ra") return R{"rendszer_var_ra", V{Ty::Int()}, Ty::Int()};
    // nyers blokkeszköz- és képfájl-elérés (a telepítőhöz és a lemezkép-készítőhöz)
    if (module == "fajl" && name == "meret") return R{"fajl_meret", V{s()}, hiba(Ty::Int())};
    if (module == "fajl" && name == "ir_helyre") return R{"fajl_ir_helyre", V{s(), Ty::Int(), Ty::Bajtok()}, semmi()};
    if (module == "fajl" && name == "olvas_helyrol") return R{"fajl_olvas_helyrol", V{s(), Ty::Int(), Ty::Int()}, hiba(Ty::Bajtok())};
    if (module == "fajl" && name == "letrehoz_meret") return R{"fajl_letrehoz_meret", V{s(), Ty::Int()}, semmi()};
    if (module == "rendszer" && name == "indit_kimenettel") return R{"rendszer_indit_kimenettel", V{s(), Ty::List((s())), s()}, hiba(Ty::Int())};
    // hálózat (runtime/halo.c): IPv4, egész számú socketleírók
    if (module == "halo" && name == "feloldas") return R{"halo_feloldas", V{s()}, hiba(s())};
    if (module == "halo" && name == "tcp_kapcsolodik") return R{"halo_tcp_kapcsolodik", V{s(), Ty::Int()}, hiba(Ty::Int())};
    if (module == "halo" && name == "tcp_figyel") return R{"halo_tcp_figyel", V{s(), Ty::Int()}, hiba(Ty::Int())};
    if (module == "halo" && name == "elfogad") return R{"halo_elfogad", V{Ty::Int()}, hiba(Ty::Int())};
    if (module == "halo" && name == "kuld") return R{"halo_kuld", V{Ty::Int(), Ty::Bajtok()}, semmi()};
    if (module == "halo" && name == "fogad") return R{"halo_fogad", V{Ty::Int(), Ty::Int()}, hiba(Ty::Bajtok())};
    if (module == "halo" && name == "bezar") return R{"halo_bezar", V{Ty::Int()}, Ty::Void()};
    if (module == "halo" && name == "idokorlat") return R{"halo_idokorlat", V{Ty::Int(), Ty::Int()}, semmi()};
    if (module == "halo" && name == "udp_nyit") return R{"halo_udp_nyit", V{s(), Ty::Int()}, hiba(Ty::Int())};
    if (module == "halo" && name == "udp_kuld") return R{"halo_udp_kuld", V{Ty::Int(), s(), Ty::Int(), Ty::Bajtok()}, semmi()};
    if (module == "halo" && name == "udp_fogad") return R{"halo_udp_fogad", V{Ty::Int(), Ty::Int()}, hiba(Ty::Bajtok())};
    if (module == "halo" && name == "felado") return R{"halo_felado", V{Ty::Int()}, s()};
    if (module == "halo" && name == "icmp_nyit") return R{"halo_icmp_nyit", V{}, hiba(Ty::Int())};
    if (module == "halo" && name == "icmp_kuld") return R{"halo_icmp_kuld", V{Ty::Int(), s(), Ty::Bajtok()}, semmi()};
    if (module == "halo" && name == "icmp_fogad") return R{"halo_icmp_fogad", V{Ty::Int(), Ty::Int()}, hiba(Ty::Bajtok())};
    if (module == "halo" && name == "ttl") return R{"halo_ttl", V{Ty::Int()}, Ty::Int()};
    if (module == "halo" && name == "szoras") return R{"halo_szoras", V{Ty::Int(), Ty::Bool()}, semmi()};
    if (module == "halo" && name == "eszkozhoz_kot") return R{"halo_eszkozhoz_kot", V{Ty::Int(), s()}, semmi()};
    if (module == "halo" && name == "felulet_fel") return R{"halo_felulet_fel", V{s()}, semmi()};
    if (module == "halo" && name == "felulet_le") return R{"halo_felulet_le", V{s()}, semmi()};
    if (module == "halo" && name == "cim_beallit") return R{"halo_cim_beallit", V{s(), s(), Ty::Int()}, semmi()};
    if (module == "halo" && name == "ut_beallit") return R{"halo_ut_beallit", V{s()}, semmi()};
    if (module == "halo" && name == "feluletek") return R{"halo_feluletek", V{}, Ty::List((s()))};
    if (module == "halo" && name == "mac") return R{"halo_mac", V{s()}, hiba(Ty::Bajtok())};
    if (module == "halo" && name == "felulet_cime") return R{"halo_felulet_cime", V{s()}, s()};
    return std::nullopt;
}

bool builtin_exists(const string& module, const string& name) {
    if (module == "bit" && bitop_lookup(name)) return true;
    if (module == "rendszer") for (auto& j : JELZESEK) if (name == j.first) return true;
    if (module == "bpf") for (auto& j : BPF_KONSTANSOK) if (name == j.first) return true;
    if (rendszer_fn(module, name) || (module == "rendszer" && name == "vedett")) return true;
    static const std::map<string, std::set<string>> M = {
        {"io", {"print", "sor", "argumentumok", "kilep"}},
        {"ido", {"var", "utana", "most", "mind"}},
        {"fajl", {"olvas", "ir", "letezik", "olvas_bajtok", "ir_bajtok"}},
        {"rendszer", {"indit", "fut", "leallit", "futtat", "kimenet"}},
        {"gpu", {"map", "reduce", "zip", "elerheto", "eszkoz"}},
        {"bit", {"szoveg", "ertek"}},
        {"bpf", {"betolt", "levalaszt", "pid", "uid", "ido", "cpu", "veletlen", "gyuru"}},
        {"math", {"gyok", "hatvany", "sin", "cos", "tan", "ln", "exp", "lefele", "felfele", "kerekit", "abs", "min", "max",
                  "veletlen", "veletlen_egesz", "PI", "E"}},
    };
    auto it = M.find(module);
    return it != M.end() && it->second.count(name);
}

const std::vector<std::pair<const char*, int64_t>> JELZESEK = {
    {"SIGHUP", 1}, {"SIGINT", 2}, {"SIGQUIT", 3}, {"SIGKILL", 9}, {"SIGUSR1", 10}, {"SIGUSR2", 12}, {"SIGPIPE", 13},
    {"SIGALRM", 14}, {"SIGTERM", 15}, {"SIGCHLD", 17}, {"SIGCONT", 18}, {"SIGSTOP", 19}, {"SIGTSTP", 20},
    {"SIGWINCH", 28}, {"SIGPWR", 30}};
const std::vector<std::pair<const char*, int64_t>> BPF_KONSTANSOK = {
    {"MEGSZAKIT", 0}, {"ELDOB", 1}, {"ATENGED", 2}, {"VISSZAKULD", 3}, {"ATIRANYIT", 4}};

optional<TExpr> builtin_const(const string& module, const string& name) {
    if (module == "bpf") {
        for (auto& j : BPF_KONSTANSOK) if (name == j.first) return int_expr(j.second);
        return std::nullopt;
    }
    if (module == "rendszer") {
        for (auto& j : JELZESEK) if (name == j.first) return int_expr(j.second);
        return std::nullopt;
    }
    double v;
    if (module == "math" && name == "PI") v = M_PI;
    else if (module == "math" && name == "E") v = M_E;
    else return std::nullopt;
    TExpr e(XK::Float, Ty::Float());
    e.f = v;
    return e;
}

// String-metódusok: futtatókörnyezeti függvény, paraméterek (a fogadó nélkül), eredmény.
optional<StrMethod> str_method(const string& name) {
    auto strs = [] { return Ty::List(Ty::Str()); };
    using S = StrMethod;
    if (name == "bajtok") return S{"str_bytes", {}, Ty::Int()};
    if (name == "szelet") return S{"str_slice", {Ty::Int(), Ty::Int()}, Ty::Str()};
    if (name == "keres") return S{"str_find", {Ty::Str()}, Ty::Int()};
    if (name == "tartalmaz") return S{"str_contains", {Ty::Str()}, Ty::Bool()};
    if (name == "kezdodik") return S{"str_starts", {Ty::Str()}, Ty::Bool()};
    if (name == "vegzodik") return S{"str_ends", {Ty::Str()}, Ty::Bool()};
    if (name == "darabol") return S{"str_split", {Ty::Str()}, strs()};
    if (name == "csere") return S{"str_replace", {Ty::Str(), Ty::Str()}, Ty::Str()};
    if (name == "nagybetus") return S{"str_upper", {}, Ty::Str()};
    if (name == "kisbetus") return S{"str_lower", {}, Ty::Str()};
    if (name == "levag") return S{"str_trim", {}, Ty::Str()};
    if (name == "ismetel") return S{"str_repeat", {Ty::Int()}, Ty::Str()};
    if (name == "karakterek") return S{"str_chars_list", {}, strs()};
    if (name == "egesz") return S{"str_to_int", {}, Ty::hibas(Ty::Int())};
    if (name == "tort") return S{"str_to_float", {}, Ty::hibas(Ty::Float())};
    return std::nullopt;
}

bool is_reserved(const string& name) {
    return Ty::from_name(name) || name == "len" || name == "Task" || name == "hiba";
}

CompileError private_error(const string& name, const string& module, Pos pos) {
    return CompileError(pos, "a(z) '" + name + "' privát a(z) '" + module + "' modulban (kívülről csak 'pub' elem érhető el)");
}

static string join(const vector<string>& v, const string& sep) {
    string s;
    for (size_t i = 0; i < v.size(); i++) s += (i ? sep : "") + v[i];
    return s;
}
static string join_ty(const vector<Ty>& v) {
    string s;
    for (size_t i = 0; i < v.size(); i++) s += (i ? ", " : "") + v[i].name();
    return s;
}

// ---- a belépési pont ----

static void bpf_ellenoriz(TProgram& program, const KepTabla& tabla) {
    for (auto& bp : program.bpf_programok) {
        bool nyom = bp.tipus.rfind("tracepoint/", 0) == 0 || bp.tipus.rfind("lsm/", 0) == 0;
        Sertes s;
        if (!kep_ellenoriz(tabla, bp.func, Cel::Bpf(nyom), s))
            throw ModuleError{s.modul, CompileError(s.pos, "a(z) '" + rovid(bp.func) + "' BPF-programban nem használható: " + s.ok + s.lanc_szoveg())};
    }
    auto csak = csak_bpf(tabla);
    std::set<string> elerheto;
    vector<string> munka;
    for (auto& p : program.bpf_programok) munka.push_back(p.func);
    while (!munka.empty()) {
        string sym = munka.back();
        munka.pop_back();
        if (!elerheto.insert(sym).second) continue;
        auto it = tabla.find(sym);
        if (it != tabla.end()) for (auto& h : it->second.hivasok) munka.push_back(h.first);
    }
    for (auto& f : program.functions) {
        auto it = tabla.find(f.symbol);
        if (it == tabla.end()) continue;
        const FnKep& kep = it->second;
        bool kozvetlen = false;
        for (auto& e : kep.elemek) if (e.first.k == KK::BpfKorny) kozvetlen = true;
        if (csak.count(f.symbol) && (kozvetlen || elerheto.count(f.symbol))) continue;
        for (auto& [h, pos] : kep.hivasok)
            if (csak.count(h))
                throw ModuleError{kep.modul, CompileError(pos, "a(z) '" + rovid(h) + "' csak BPF-programban futhat (BPF-környezetet használ), natív kódból nem hívható")};
    }
    for (auto& f : program.functions) f.csak_bpf = csak.count(f.symbol) > 0;
}

TProgram check(const vector<SourceModule>& modules) { return check_cel(modules, true); }

TProgram check_cel(const vector<SourceModule>& modules, bool kell_main) {
    Checker checker;
    checker.kell_main = kell_main;
    checker.modules = &modules;
    for (size_t i = 0; i < modules.size(); i++) checker.index[modules[i].name] = i;
    for (size_t i = 0; i < modules.size(); i++) {
        try { checker.module(i); }
        catch (CompileError& err) { size_t m = err.modul.value_or(i); throw ModuleError{m, err}; }
    }
    KepTabla tabla = std::move(checker.kepessegek);
    vector<TFunction> functions = std::move(checker.functions);
    for (auto& f : checker.peldany_fuggvenyek) functions.push_back(std::move(f));
    TProgram program;
    program.records = std::move(checker.records);
    program.globals = std::move(checker.globals);
    program.functions = std::move(functions);
    program.konyvtarak.assign(checker.konyvtarak.begin(), checker.konyvtarak.end());
    program.bpf_mapok = std::move(checker.bpf_mapok);
    program.bpf_programok = std::move(checker.bpf_programok);
    for (auto& m : modules) program.forrasok.emplace_back(m.name, m.file);
    program.initek = std::move(checker.initek);
    gpu_validate(program, tabla);
    parhuzamos_validate(program, tabla);
    bpf_ellenoriz(program, tabla);
    return program;
}

static const uint32_t BPF_MAP_MERET = 10240;
