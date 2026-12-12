#include "kepesseg.hpp"

using std::string;
using std::vector;

string Kepesseg::leiras() const {
    switch (k) {
        case KK::Heap: return s + " (heapfoglalás)";
        case KK::Lebegopontos: return "lebegőpontos szám";
        case KK::FixSzam: return "fix szélességű szám (u8 … i32)";
        case KK::Csomag: return "packed record";
        case KK::Rekord: return "rekord (heapfoglalás)";
        case KK::RekordKeszites: return "rekord létrehozása";
        case KK::RekordOsszevetes: return "rekordok összehasonlítása";
        case KK::ModulAllapot: return "modulváltozó használata";
        case KK::BpfMap: return "BPF-map";
        case KK::Async: return "async művelet (async fn, await, feladat)";
        case KK::Kiiras: return "kiírás (print)";
        case KK::Atiranyitas: return "átirányítás (>, >>, <, 2>)";
        case KK::Rendszer: {
            string n = s;
            size_t p = n.find('_');
            if (p != string::npos) n.replace(p, 1, ".");
            return "a(z) '" + n + "' beépített függvény";
        }
        case KK::Kulso: return "C-függvény vagy nyers mutató";
        case KK::FuggvenyErtek: return "függvényérték hívása";
        case KK::NemKorlatosCiklus: return "nem korlátos ciklus (" + s + ")";
        case KK::MezoIras: return "rekordmező írása";
        case KK::Atom: return "atom (futtatókörnyezeti objektum)";
        case KK::BpfKorny: return "BPF-környezet (bpf.Xdp, bpf.Tracepoint, bpf.Lsm) vagy BPF-művelet";
        case KK::BpfFolyamat: return "a futó folyamat adata (bpf.pid, bpf.uid)";
    }
    return "";
}

void FnKep::felvesz(Kepesseg k, Pos pos) {
    for (auto& e : elemek) if (e.first == k) return;
    elemek.emplace_back(std::move(k), pos);
}

void FnKep::hiv(const string& func, Pos pos) {
    for (auto& h : hivasok) if (h.first == func) return;
    hivasok.emplace_back(func, pos);
}

static bool tiszta_rendszer(const string& nev) {
    static const char* E[] = {"str_", "list_", "map_", "bajtok_", "atom_", "bit_", "math_", "par"};
    bool van = false;
    for (auto e : E) if (nev.rfind(e, 0) == 0) van = true;
    return van && nev.rfind("math_veletlen", 0) != 0;
}

bool Cel::tiltott(const Kepesseg& k) const {
    switch (this->k) {
        case CelK::Parhuzamos:
            switch (k.k) {
                case KK::ModulAllapot: case KK::Kiiras: case KK::Atiranyitas: case KK::Async: case KK::Kulso: case KK::BpfMap:
                case KK::BpfKorny: case KK::BpfFolyamat: case KK::FuggvenyErtek: return true;
                case KK::Rendszer: return !tiszta_rendszer(k.s);
                default: return false;
            }
        case CelK::Gpu:
            return !(k.k == KK::Lebegopontos || k.k == KK::NemKorlatosCiklus || k.k == KK::FixSzam || k.k == KK::Csomag || k.k == KK::Rekord);
        case CelK::Bpf:
            switch (k.k) {
                case KK::FixSzam: case KK::Csomag: case KK::BpfMap: case KK::BpfKorny: case KK::RekordKeszites: return false;
                case KK::BpfFolyamat: return !nyomkoveto;
                default: return true;
            }
    }
    return false;
}

string Sertes::lanc_szoveg() const {
    if (lanc.size() < 2) return "";
    string s = " (hívásláncon át: ";
    for (size_t i = 0; i < lanc.size(); i++) s += (i ? " → " : "") + lanc[i];
    return s + ")";
}

string rovid(const string& symbol) {
    size_t p = symbol.rfind('.');
    return p == string::npos ? symbol : symbol.substr(p + 1);
}

namespace {
bool bejar(const KepTabla& tabla, const string& symbol, Cel cel, vector<string>& verem, std::set<string>& kesz, Sertes& s) {
    if (kesz.count(symbol)) return true;
    auto it = tabla.find(symbol);
    if (it == tabla.end()) return true;
    const FnKep& kep = it->second;
    verem.push_back(symbol);
    auto lanc = [&]() { vector<string> v; for (auto& x : verem) v.push_back(rovid(x)); return v; };
    for (auto& [k, pos] : kep.elemek)
        if (cel.tiltott(k)) { s = Sertes{kep.modul, pos, k.leiras(), lanc()}; return false; }
    for (auto& [hivott, pos] : kep.hivasok) {
        bool veremben = false;
        for (auto& x : verem) if (x == hivott) veremben = true;
        if (cel.k == CelK::Parhuzamos && veremben) continue;
        if (veremben) {
            s = Sertes{kep.modul, pos, "rekurzió ('" + rovid(hivott) + "' önmagát hívja)", lanc()};
            return false;
        }
        if (!bejar(tabla, hivott, cel, verem, kesz, s)) return false;
    }
    verem.pop_back();
    kesz.insert(symbol);
    return true;
}
}  // namespace

bool kep_ellenoriz(const KepTabla& tabla, const string& belepo, Cel cel, Sertes& s) {
    std::set<string> kesz;
    vector<string> verem;
    return bejar(tabla, belepo, cel, verem, kesz, s);
}

std::set<string> csak_bpf(const KepTabla& tabla) {
    std::set<string> halmaz;
    for (auto& [s, k] : tabla)
        for (auto& [e, _] : k.elemek) if (e.k == KK::BpfKorny) { halmaz.insert(s); break; }
    for (;;) {
        vector<string> uj;
        for (auto& [s, k] : tabla) {
            if (halmaz.count(s)) continue;
            for (auto& [h, _] : k.hivasok) if (halmaz.count(h)) { uj.push_back(s); break; }
        }
        if (uj.empty()) return halmaz;
        halmaz.insert(uj.begin(), uj.end());
    }
}

vector<Kepesseg> kep_kifejezes(const TExpr& e, const std::function<bool(RecordId)>& packed) {
    vector<Kepesseg> ki;
    if (e.kind == XK::Bpf && e.bpfop.k == BpfOpK::Olvas) { ki.emplace_back(KK::BpfKorny); return ki; }
    switch (e.ty.k) {
        case TyK::Str: ki.emplace_back(KK::Heap, "string"); break;
        case TyK::Atom: ki.emplace_back(KK::Atom); break;
        case TyK::List: ki.emplace_back(KK::Heap, "lista"); break;
        case TyK::Map: ki.emplace_back(KK::Heap, "szótár"); break;
        case TyK::Bajtok: ki.emplace_back(KK::Heap, "bájtsor"); break;
        case TyK::Tuple: ki.emplace_back(KK::Heap, "ennes"); break;
        case TyK::Enum: ki.emplace_back(KK::Heap, "felsorolt típus"); break;
        case TyK::Fn: ki.emplace_back(KK::Heap, "függvényérték (closure)"); break;
        case TyK::Task: ki.emplace_back(KK::Async); break;
        case TyK::Csatorna: ki.emplace_back(KK::Heap, "csatorna"); break;
        case TyK::Fallible: ki.emplace_back(KK::Heap, "hibaérték (T!)"); break;
        case TyK::Record: ki.emplace_back(packed(e.ty.id) ? KK::Csomag : KK::Rekord); break;
        case TyK::Float: case TyK::F32: ki.emplace_back(KK::Lebegopontos); break;
        case TyK::Fixed: ki.emplace_back(KK::FixSzam); break;
        case TyK::Mutato: ki.emplace_back(KK::Kulso); break;
        case TyK::BpfKorny: case TyK::BpfUt: case TyK::BpfGyuru: ki.emplace_back(KK::BpfKorny); break;
        case TyK::Int: case TyK::Bool: case TyK::Void: case TyK::Unknown: break;
    }
    switch (e.kind) {
        case XK::Bpf:
            ki.emplace_back(KK::BpfKorny);
            if (e.bpfop.k == BpfOpK::Pid || e.bpfop.k == BpfOpK::Uid) ki.emplace_back(KK::BpfFolyamat);
            break;
        case XK::Global: ki.emplace_back(KK::ModulAllapot); break;
        case XK::Print: ki.emplace_back(KK::Kiiras); break;
        case XK::KulsoHivas: ki.emplace_back(KK::Kulso); break;
        case XK::Await: case XK::Spawn: ki.emplace_back(KK::Async); break;
        case XK::Builtin: {
            string nev, d = builtin_debug_nev(e.builtin);
            for (size_t i = 0; i < d.size(); i++) {
                if (isupper((unsigned char)d[i]) && i > 0) nev += '_';
                nev += (char)tolower((unsigned char)d[i]);
            }
            ki.emplace_back(KK::Rendszer, nev);
            break;
        }
        case XK::RtCall:
            if (e.s.rfind("bpf_map_", 0) == 0) ki.emplace_back(KK::BpfMap);
            else if (e.s == "bpf_gyuru_kuld") { ki.emplace_back(KK::BpfMap); ki.emplace_back(KK::BpfKorny); }
            else if (e.s.rfind("math_", 0) == 0 && e.s.rfind("math_veletlen", 0) != 0) {}
            else ki.emplace_back(KK::Rendszer, e.s);
            break;
        case XK::CallValue: ki.emplace_back(KK::FuggvenyErtek); break;
        case XK::ListOp:
            if (!((*e.y).kind == XK::Closure || (*e.y).kind == XK::FnRef)) ki.emplace_back(KK::FuggvenyErtek);
            if (listop_parhuzamos(e.listop)) ki.emplace_back(KK::Rendszer, "par");
            break;
        case XK::Gpu: ki.emplace_back(KK::Rendszer, "gpu"); break;
        case XK::Float: ki.emplace_back(KK::Lebegopontos); break;
        case XK::Record:
            if (e.ty.k == TyK::Record) {
                if (packed(e.id)) ki.emplace_back(KK::RekordKeszites); else ki.emplace_back(KK::Heap, "rekord");
            }
            break;
        case XK::Static: if (e.ty.k == TyK::Record) ki.emplace_back(KK::RekordKeszites); break;
        case XK::Binary: if ((*e.x).ty.k == TyK::Record) ki.emplace_back(KK::RekordOsszevetes); break;
        default: break;
    }
    return ki;
}
