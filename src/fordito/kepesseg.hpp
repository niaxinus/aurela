// Képesség-ellenőrző (a Rust `kepesseg.rs` portja): a fordító minden függvényhez feljegyzi, milyen
// képességeket használ és kit hív; minden fordítási cél (GPU, BPF, párhuzamos) egy tiltólista erre.
#pragma once
#include <functional>
#include <optional>
#include <set>
#include <string>
#include <unordered_map>
#include <vector>
#include "error.hpp"
#include "tast.hpp"

enum class KK { Heap, Lebegopontos, FixSzam, Csomag, Rekord, RekordKeszites, RekordOsszevetes, ModulAllapot, BpfMap,
                Async, Kiiras, Atiranyitas, Rendszer, Kulso, FuggvenyErtek, NemKorlatosCiklus, MezoIras, Atom, BpfKorny,
                BpfFolyamat };

struct Kepesseg {
    KK k = KK::Heap;
    std::string s;  // Heap: fajta | Rendszer: név | NemKorlatosCiklus: fajta
    Kepesseg() = default;
    Kepesseg(KK k_, std::string s_ = "") : k(k_), s(std::move(s_)) {}
    bool operator==(const Kepesseg&) const = default;
    std::string leiras() const;
};

// Egy függvény képességei: az első előfordulások (helyükkel) és a hívott függvények.
struct FnKep {
    size_t modul = 0;
    std::vector<std::pair<Kepesseg, Pos>> elemek;
    std::vector<std::pair<std::string, Pos>> hivasok;
    FnKep() = default;
    explicit FnKep(size_t m) : modul(m) {}
    void felvesz(Kepesseg k, Pos pos);
    void hiv(const std::string& func, Pos pos);
};

enum class CelK { Gpu, Bpf, Parhuzamos };
struct Cel {
    CelK k = CelK::Gpu;
    bool nyomkoveto = false;
    static Cel Gpu() { return {CelK::Gpu, false}; }
    static Cel Bpf(bool nyomkoveto) { return {CelK::Bpf, nyomkoveto}; }
    static Cel Parhuzamos() { return {CelK::Parhuzamos, false}; }
    bool tiltott(const Kepesseg& k) const;
    bool operator==(const Cel&) const = default;
};

// A megsértett korlát: hol (modul, hely), mi, és melyik hívásláncon át.
struct Sertes {
    size_t modul = 0;
    Pos pos;
    std::string ok;
    std::vector<std::string> lanc;
    std::string lanc_szoveg() const;
};

using KepTabla = std::unordered_map<std::string, FnKep>;

// `main.f.lambda0` → `lambda0`, `geo.f` → `f`
std::string rovid(const std::string& symbol);
// A belépési pontból elérhető függvények ellenőrzése; sértés esetén kitölti `s`-t és false-t ad.
bool kep_ellenoriz(const KepTabla& tabla, const std::string& belepo, Cel cel, Sertes& s);
std::set<std::string> csak_bpf(const KepTabla& tabla);
// Egy kifejezés közvetlen képességei (a részkifejezéseiét a típusellenőrző külön jegyzi fel).
std::vector<Kepesseg> kep_kifejezes(const TExpr& e, const std::function<bool(RecordId)>& packed);
