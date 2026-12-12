#include "fuggoseg.hpp"
#include <cstdio>
#include <cstring>
#include <cerrno>
#include <cstdlib>
#include <fstream>
#include <set>
#include <sstream>
#include <unistd.h>
#include "proc.hpp"

namespace fs = std::filesystem;
using std::map;
using std::optional;
using std::pair;
using std::string;
using std::vector;

namespace {

struct Rogzites {
    string url, ref, commit;
    bool operator==(const Rogzites&) const = default;
};

const char* LOCK_FEJ = "# aurela.lock – az aurela.toml git-függőségeinek rögzített változata.\n# Az `aurela frissit` írja újra; kézzel ne szerkeszd.\n";

string trim(const string& s) {
    auto sp = [](char c) { return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\v' || c == '\f'; };
    size_t a = 0, b = s.size();
    while (a < b && sp(s[a])) a++;
    while (b > a && sp(s[b - 1])) b--;
    return s.substr(a, b - a);
}
string trim_start(const string& s) {
    size_t a = 0;
    while (a < s.size() && (s[a] == ' ' || s[a] == '\t' || s[a] == '\n' || s[a] == '\r' || s[a] == '\v' || s[a] == '\f')) a++;
    return s.substr(a);
}
bool starts(const string& s, char c) { return !s.empty() && s[0] == c; }
bool ends(const string& s, char c) { return !s.empty() && s.back() == c; }

optional<string> olvas(const fs::path& p) {
    std::ifstream f(p, std::ios::binary);
    if (!f || fs::is_directory(p)) return std::nullopt;
    std::stringstream ss; ss << f.rdbuf();
    return ss.str();
}

vector<string> sorok(const string& src) {
    vector<string> v;
    size_t i = 0;
    while (i < src.size()) {
        size_t e = src.find('\n', i);
        size_t end = e == string::npos ? src.size() : e;
        string l = src.substr(i, end - i);
        if (!l.empty() && l.back() == '\r') l.pop_back();
        v.push_back(std::move(l));
        if (e == string::npos) break;
        i = e + 1;
    }
    return v;
}

// Egy `"…"` szöveg a sor elejéről; a maradékkal.
optional<pair<string, string>> szoveg(const string& s0) {
    string s = trim_start(s0);
    if (!starts(s, '"')) return std::nullopt;
    string rest = s.substr(1);
    size_t veg = rest.find('"');
    if (veg == string::npos) return std::nullopt;
    return pair<string, string>{rest.substr(0, veg), rest.substr(veg + 1)};
}

// `{ kulcs = "érték", … }` → kulcs–érték párok
vector<pair<string, string>> sortabla(const string& ertek) {
    string t = trim(ertek);
    if (!(starts(t, '{') && ends(t, '}') && t.size() >= 2))
        throw StrHiba{"a függőség leírása { … } között álljon, pl. { git = \"https://…\" }"};
    string s = trim(t.substr(1, t.size() - 2));
    vector<pair<string, string>> ki;
    while (!s.empty()) {
        size_t eq = s.find('=');
        if (eq == string::npos) throw StrHiba{"várt: kulcs = \"érték\""};
        string kulcs = s.substr(0, eq);
        auto sz = szoveg(s.substr(eq + 1));
        if (!sz) throw StrHiba{"az érték idézőjelek között álljon"};
        ki.emplace_back(trim(kulcs), sz->first);
        s = trim_start(sz->second);
        if (starts(s, ',')) s = s.substr(1);
        s = trim_start(s);
    }
    return ki;
}

optional<string> kap(const vector<pair<string, string>>& parok, const string& k) {
    for (auto& p : parok) if (p.first == k) return p.second;
    return std::nullopt;
}

map<string, Rogzites> lock_olvas(const fs::path& ut) {
    map<string, Rogzites> ki;
    auto src = olvas(ut);
    if (!src) return ki;
    auto L = sorok(*src);
    for (size_t i = 0; i < L.size(); i++) {
        string sor = trim(L[i]);
        if (sor.empty() || sor[0] == '#') continue;
        auto hiba = [&](const string& m) { return StrHiba{ut.string() + ":" + std::to_string(i + 1) + ": " + m + " (az `aurela frissit` újraírja)"}; };
        size_t eq = sor.find('=');
        if (eq == string::npos) throw hiba("hibás sor");
        vector<pair<string, string>> parok;
        try { parok = sortabla(sor.substr(eq + 1)); } catch (StrHiba& e) { throw hiba(e.msg); }
        auto url = kap(parok, "git"), commit = kap(parok, "commit");
        if (!url || !commit) throw hiba("várt: nev = { git = \"…\", ref = \"…\", commit = \"…\" }");
        ki[trim(sor.substr(0, eq))] = Rogzites{*url, kap(parok, "ref").value_or(""), *commit};
    }
    return ki;
}

void lock_ir(const fs::path& ut, const map<string, Rogzites>& lock) {
    string s = LOCK_FEJ;
    for (auto& [nev, r] : lock)
        s += nev + " = { git = \"" + r.url + "\", ref = \"" + r.ref + "\", commit = \"" + r.commit + "\" }\n";
    auto regi = olvas(ut);
    if (regi && *regi == s) return;
    std::ofstream f(ut, std::ios::binary);
    f << s;
    if (!f) throw StrHiba{"nem írható: " + ut.string() + ": " + strerror(errno)};
}

fs::path gyorsitotar() {
    if (const char* d = getenv("AURELA_GYORSITOTAR")) return d;
    if (const char* d = getenv("XDG_CACHE_HOME")) return fs::path(d) / "aurela";
    const char* h = getenv("HOME");
    return fs::path(h ? h : "/tmp") / ".cache" / "aurela";
}

// FNV-1a
string lenyomat(const string& s) {
    uint64_t h = 0xcbf29ce484222325ull;
    for (unsigned char b : s) { h ^= b; h *= 0x100000001b3ull; }
    char buf[20];
    snprintf(buf, sizeof buf, "%016llx", (unsigned long long)h);
    return buf;
}

string git(const vector<string>& args, const fs::path* hol = nullptr) {
    vector<string> a{"git"};
    if (hol) { a.push_back("--git-dir"); a.push_back(hol->string()); }
    a.insert(a.end(), args.begin(), args.end());
    auto k = proc_futtat(a);
    if (!k.indult) throw StrHiba{"a git nem indítható (telepítve van?): " + k.hiba};
    if (k.kod != 0) {
        string j;
        for (size_t i = 0; i < args.size(); i++) j += (i ? " " : "") + args[i];
        throw StrHiba{"git " + j + ": " + trim(k.err)};
    }
    return trim(k.out);
}

fs::path tukor(const string& nev, const string& url, bool frissit) {
    fs::path alap = gyorsitotar() / "git" / (nev + "-" + lenyomat(url));
    fs::path t = alap / "tukor.git";
    if (!fs::exists(t)) {
        std::error_code ec;
        fs::create_directories(alap, ec);
        if (ec) throw StrHiba{"nem hozható létre: " + alap.string() + ": " + ec.message()};
        fprintf(stderr, "aurela: függőség letöltése: %s (%s)\n", nev.c_str(), url.c_str());
        auto k = proc_futtat({"git", "clone", "--quiet", "--mirror", url, t.string()});
        if (!k.indult) throw StrHiba{"a git nem indítható (telepítve van?): " + k.hiba};
        if (k.kod != 0) {
            fs::remove_all(t, ec);
            throw StrHiba{"a(z) '" + nev + "' függőség nem tölthető le (" + url + "): " + trim(k.err)};
        }
    } else if (frissit) {
        fprintf(stderr, "aurela: függőség frissítése: %s (%s)\n", nev.c_str(), url.c_str());
        try { git({"fetch", "--quiet", "--prune", "origin", "+refs/*:refs/*"}, &t); }
        catch (StrHiba& e) { throw StrHiba{"a(z) '" + nev + "' függőség nem frissíthető: " + e.msg}; }
    }
    return t;
}

fs::path pillanatkep(const string& nev, const string& url, const string& commit) {
    fs::path alap = gyorsitotar() / "git" / (nev + "-" + lenyomat(url));
    fs::path cel = alap / commit;
    if (fs::exists(cel)) return cel;
    fs::path t = tukor(nev, url, false);
    string ck = commit + "^{commit}";
    try { git({"cat-file", "-e", ck}, &t); }
    catch (StrHiba&) {
        t = tukor(nev, url, true);
        try { git({"cat-file", "-e", ck}, &t); }
        catch (StrHiba&) { throw StrHiba{"a(z) '" + nev + "' függőség rögzített commitja (" + commit + ") nincs a tárolóban; `aurela frissit`"}; }
    }
    fs::path ideigl = alap / ("." + commit + "." + std::to_string(getpid()));
    std::error_code ec;
    fs::remove_all(ideigl, ec);
    fs::create_directories(ideigl, ec);
    if (ec) throw StrHiba{"nem hozható létre: " + ideigl.string() + ": " + ec.message()};
    auto arch = proc_futtat({"git", "--git-dir", t.string(), "archive", "--format=tar", commit});
    if (!arch.indult) throw StrHiba{"git archive: " + arch.hiba};
    if (arch.kod != 0) throw StrHiba{"git archive " + commit + ": " + trim(arch.err)};
    auto tar = proc_futtat({"tar", "-x", "-C", ideigl.string()}, &arch.out);
    if (!tar.indult) throw StrHiba{"tar: " + tar.hiba};
    if (tar.kod != 0) throw StrHiba{"a(z) '" + nev + "' függőség nem csomagolható ki"};
    fs::rename(ideigl, cel, ec);
    if (ec) fs::remove_all(ideigl, ec);
    return cel;
}

string git_commit(const string& nev, const string& url, const optional<string>& ref_, map<string, Rogzites>& lock, bool frissit) {
    string r = ref_.value_or("");
    auto it = lock.find(nev);
    if (it != lock.end() && !frissit && it->second.url == url && it->second.ref == r) return it->second.commit;
    fs::path t = tukor(nev, url, frissit || it != lock.end());
    string cel = r.empty() ? "HEAD" : r;
    string commit;
    try { commit = git({"rev-parse", "--verify", "--quiet", cel + "^{commit}"}, &t); }
    catch (StrHiba&) { throw StrHiba{"a(z) '" + nev + "' függőségben nincs ilyen ág, címke vagy commit: '" + cel + "'"}; }
    lock[nev] = Rogzites{url, r, commit};
    return commit;
}

fs::path kanon(const fs::path& p) {
    std::error_code ec;
    auto c = fs::canonical(p, ec);
    return ec ? p : c;
}

void projekt_utjai(const fs::path& dir, map<string, Rogzites>& lock, bool frissit, std::set<fs::path>& latott,
                   std::set<string>& hasznalt, vector<fs::path>& ki) {
    if (!latott.insert(kanon(dir)).second) return;
    auto p = toml_olvas(dir);
    if (!p) return;
    ki.insert(ki.end(), p->utak.begin(), p->utak.end());
    for (auto& [nev, forras] : p->fuggosegek) {
        fs::path konyvtar;
        if (!forras.git) {
            if (!fs::is_directory(forras.ut))
                throw StrHiba{(dir / "aurela.toml").string() + ": a(z) '" + nev + "' függőség könyvtára nem található: " + forras.ut.string()};
            konyvtar = forras.ut;
        } else {
            hasznalt.insert(nev);
            string commit = git_commit(nev, forras.url, forras.ref, lock, frissit);
            konyvtar = pillanatkep(nev, forras.url, commit);
        }
        ki.push_back(konyvtar);
        projekt_utjai(konyvtar, lock, frissit, latott, hasznalt, ki);
    }
}

}  // namespace

optional<FuggProjekt> toml_olvas(const fs::path& dir) {
    fs::path toml = dir / "aurela.toml";
    auto src = olvas(toml);
    if (!src) return std::nullopt;
    auto hiba = [&](size_t i, const string& m) { return StrHiba{toml.string() + ":" + std::to_string(i + 1) + ": " + m}; };
    FuggProjekt p;
    string szakasz;
    auto L = sorok(*src);
    for (size_t i = 0; i < L.size(); i++) {
        const string& sor0 = L[i];
        bool idezet = false;
        size_t veg = sor0.size();
        for (size_t k = 0; k < sor0.size(); k++) {
            if (sor0[k] == '"') idezet = !idezet;
            else if (sor0[k] == '#' && !idezet) { veg = k; break; }
        }
        string sor = trim(sor0.substr(0, veg));
        if (sor.empty()) continue;
        if (starts(sor, '[') && ends(sor, ']') && sor.size() >= 2) {
            szakasz = trim(sor.substr(1, sor.size() - 2));
            if (szakasz != "fuggosegek") throw hiba(i, "ismeretlen szakasz: [" + szakasz + "] (létezik: [fuggosegek])");
            continue;
        }
        size_t eq = sor.find('=');
        if (eq == string::npos) throw hiba(i, "várt: kulcs = érték");
        string kulcs = trim(sor.substr(0, eq)), ertek = trim(sor.substr(eq + 1));
        if (szakasz.empty()) {
            if (kulcs == "utak") {
                if (!(starts(ertek, '[') && ends(ertek, ']') && ertek.size() >= 2))
                    throw hiba(i, "az utak egy szöveglista: utak = [\"../konyvtar\"]");
                string lista = ertek.substr(1, ertek.size() - 2);
                size_t a = 0;
                for (;;) {
                    size_t c = lista.find(',', a);
                    string elem = trim(lista.substr(a, c == string::npos ? string::npos : c - a));
                    if (!elem.empty()) {
                        if (!(starts(elem, '"') && ends(elem, '"') && elem.size() >= 2))
                            throw hiba(i, "az út idézőjelek között álljon: " + elem);
                        p.utak.push_back(dir / elem.substr(1, elem.size() - 2));
                    }
                    if (c == string::npos) break;
                    a = c + 1;
                }
            } else if (kulcs == "nev" || kulcs == "valtozat" || kulcs == "verzio" || kulcs == "leiras") {
            } else throw hiba(i, "ismeretlen beállítás: '" + kulcs + "' (létezik: nev, verzio, leiras, utak, [fuggosegek])");
            continue;
        }
        vector<pair<string, string>> parok;
        try { parok = sortabla(ertek); } catch (StrHiba& e) { throw hiba(i, e.msg); }
        for (auto& pr : parok)
            if (pr.first != "ut" && pr.first != "git" && pr.first != "ref")
                throw hiba(i, "ismeretlen kulcs a függőségben: '" + pr.first + "' (létezik: ut, git, ref)");
        auto ut = kap(parok, "ut"), git_ = kap(parok, "git");
        Forras f;
        if (ut && !git_) {
            if (kap(parok, "ref")) throw hiba(i, "a 'ref' csak git-függőséghez adható meg");
            f.ut = dir / *ut;
        } else if (!ut && git_) {
            f.git = true; f.url = *git_; f.ref = kap(parok, "ref");
        } else throw hiba(i, "a függőség vagy helyi út (ut = \"…\"), vagy git-cím (git = \"…\")");
        for (auto& e : p.fuggosegek) if (e.first == kulcs) throw hiba(i, "ismétlődő függőség: '" + kulcs + "'");
        p.fuggosegek.emplace_back(kulcs, std::move(f));
    }
    return p;
}

vector<fs::path> fugg_keresesi_utak(const fs::path& root, bool frissit) {
    fs::path kezdo = kanon(root.empty() ? fs::path(".") : root);
    for (fs::path dir = kezdo;; dir = dir.parent_path()) {
        if (fs::is_regular_file(dir / "aurela.toml")) {
            fs::path lock_ut = dir / "aurela.lock";
            auto lock = lock_olvas(lock_ut);
            auto elotte = lock;
            vector<fs::path> ki;
            std::set<string> hasznalt;
            std::set<fs::path> latott;
            projekt_utjai(dir, lock, frissit, latott, hasznalt, ki);
            for (auto it = lock.begin(); it != lock.end();) it = hasznalt.count(it->first) ? std::next(it) : lock.erase(it);
            if (lock != elotte || (frissit && !lock.empty())) lock_ir(lock_ut, lock);
            return ki;
        }
        if (dir == dir.root_path() || !dir.has_parent_path()) break;
    }
    return {};
}
