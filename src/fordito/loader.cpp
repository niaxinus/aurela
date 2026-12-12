#include "loader.hpp"
#include <cerrno>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <set>
#include <sstream>
#include "fuggoseg.hpp"
#include "lexer.hpp"
#include "parser.hpp"

namespace fs = std::filesystem;
using std::string;
using std::vector;

const vector<string> BUILTIN_MODULES = {"io", "ido", "fajl", "math", "gpu", "bit", "rendszer", "terminal", "memoria", "bpf", "halo"};
const char* const ENTRY_MODULE = "main";

namespace {

thread_local std::map<fs::path, string> FELULIRT;

fs::path kanon(const fs::path& p) {
    std::error_code ec;
    auto c = fs::canonical(p, ec);
    return ec ? p : c;
}

bool builtin(const string& n) {
    for (auto& b : BUILTIN_MODULES) if (b == n) return true;
    return false;
}

// Fájl beolvasása; hiba esetén errno-t ad (ENOENT = nem található).
bool beolvas(const fs::path& p, string& ki, int& err) {
    std::error_code ec;
    if (fs::is_directory(p, ec)) { err = EISDIR; return false; }
    std::ifstream f(p, std::ios::binary);
    if (!f) { err = errno ? errno : ENOENT; return false; }
    std::stringstream ss; ss << f.rdbuf();
    ki = ss.str();
    return true;
}

bool forras_olvas(const fs::path& file, string& ki, int& err) {
    auto it = FELULIRT.find(kanon(file));
    if (it != FELULIRT.end()) { ki = it->second; return true; }
    return beolvas(file, ki, err);
}

string trim(const string& s) {
    auto sp = [](char c) { return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\v' || c == '\f'; };
    size_t a = 0, b = s.size();
    while (a < b && sp(s[a])) a++;
    while (b > a && sp(s[b - 1])) b--;
    return s.substr(a, b - a);
}

// Önálló program-e a fájl (`module main` deklaráció)
bool program_e(const fs::path& p) {
    string src; int err;
    if (!beolvas(p, src, err)) return false;
    size_t i = 0;
    while (i <= src.size()) {
        size_t e = src.find('\n', i);
        string l = src.substr(i, e == string::npos ? string::npos : e - i);
        if (!l.empty() && l.back() == '\r') l.pop_back();
        while (l.rfind("unsafe ", 0) == 0) l = l.substr(7);
        if (trim(l) == "module main") return true;
        if (e == string::npos) break;
        i = e + 1;
    }
    return false;
}

vector<fs::path> env_utak() {
    vector<fs::path> v;
    if (const char* e = getenv("AURELA_UT")) {
        string s = e;
        size_t a = 0;
        for (;;) {
            size_t c = s.find(':', a);
            string part = s.substr(a, c == string::npos ? string::npos : c - a);
            if (!part.empty()) v.push_back(part);
            if (c == string::npos) break;
            a = c + 1;
        }
    }
    return v;
}

string os_hiba(int e) { return string(strerror(e)) + " (os error " + std::to_string(e) + ")"; }

struct Origin { const SourceModule* m; const Use* u; };

struct Loader {
    vector<fs::path> utak;
    fs::path belepo;
    vector<SourceModule> modules;
    std::map<fs::path, bool> state;  // false: InProgress, true: Done
    vector<string> stack;

    // A `use` sor helyén jelentett hiba (vagy sima szöveg, ha nincs eredet).
    static string at_origin(const Origin* o, const string& msg) {
        return o ? o->m->render_error(CompileError(o->u->pos, msg)) : msg;
    }

    void visit(const string& name, const fs::path& file, const Origin* origin) {
        string src; int err = 0;
        if (!forras_olvas(file, src, err)) {
            string msg;
            if (origin && err == ENOENT) msg = "nem található a(z) '" + name + "' modul (keresve: " + file.string() + ")";
            else if (origin) msg = "nem olvasható a(z) '" + name + "' modul: " + file.string() + ": " + os_hiba(err);
            else msg = "nem olvasható a fájl: " + file.string() + ": " + os_hiba(err);
            throw StrHiba{at_origin(origin, msg)};
        }
        fs::path key = kanon(file);
        auto it = state.find(key);
        if (it != state.end()) {
            if (it->second) return;
            string cycle;
            for (auto& s : stack) cycle += s + " -> ";
            cycle += name;
            throw StrHiba{at_origin(origin, "körkörös import: " + cycle)};
        }
        state[key] = false;
        stack.push_back(name);

        string file_name = file.string();
        SourceModule module;
        module.name = name;
        module.file = file;
        try {
            module.ast = parse_src(lex(src), src);
        } catch (CompileError& e) {
            throw StrHiba{e.render(file_name, src)};
        }
        module.src = std::move(src);

        check_decl(module);

        for (const Use& u : module.ast.uses) {
            string dotted;
            for (size_t i = 0; i < u.path.size(); i++) dotted += (i ? "." : "") + u.path[i];
            // a beépített modul nevét egy saját modul (fájl) elfedi
            bool sajat_van = false;
            for (auto& alap : utak) {
                fs::path p = alap / u.path[0];
                p.replace_extension(".aur");
                std::error_code ec;
                if (fs::is_regular_file(p, ec)) {
                    std::error_code ec2;
                    auto k = fs::canonical(p, ec2);
                    if ((ec2 || k != belepo) && !program_e(p)) { sajat_van = true; break; }
                }
            }
            if (u.path.size() == 1 && builtin(u.path[0]) && !sajat_van) continue;
            if (builtin(u.path[0]) && !sajat_van)
                throw StrHiba{module.render_error(CompileError(u.pos, "ismeretlen modul: '" + dotted + "'"))};
            auto jelolt = [&](const fs::path& alap) {
                fs::path path = alap;
                for (auto& part : u.path) path /= part;
                path.replace_extension(".aur");
                return path;
            };
            fs::path path = jelolt(utak[0]);
            for (auto& a : utak) {
                fs::path c = jelolt(a);
                std::error_code ec;
                if (fs::is_regular_file(c, ec)) { path = c; break; }
            }
            Origin o{&module, &u};
            visit(dotted, path, &o);
        }

        stack.pop_back();
        state[key] = true;
        modules.push_back(std::move(module));
    }

    // A `module név` sor, ha van, egyezzen a fájl nevével (a belépő fájlnál `main` is lehet).
    static void check_decl(const SourceModule& m) {
        if (!m.ast.decl) return;
        const string& decl = m.ast.decl->first;
        string stem = m.file.stem().string();
        bool is_entry = m.name == ENTRY_MODULE;
        if (decl == stem || (is_entry && decl == ENTRY_MODULE)) return;
        string expected = is_entry ? string("'") + ENTRY_MODULE + "' vagy '" + stem + "'" : "'" + stem + "'";
        throw StrHiba{m.render_error(CompileError(m.ast.decl->second,
            "a modul neve a fájlnévből adódik: itt " + expected + " lehet, nem '" + decl + "'"))};
    }
};

}  // namespace

vector<fs::path> keresesi_utak(const fs::path& fajl) {
    fs::path root = fajl.parent_path();
    vector<fs::path> utak{root};
    try { auto p = fugg_keresesi_utak(root, false); utak.insert(utak.end(), p.begin(), p.end()); } catch (StrHiba&) {}
    auto e = env_utak();
    utak.insert(utak.end(), e.begin(), e.end());
    return utak;
}

vector<SourceModule> load_from(const fs::path& entry, const fs::path& root) {
    vector<fs::path> utak{root};
    auto p = fugg_keresesi_utak(root, false);
    utak.insert(utak.end(), p.begin(), p.end());
    auto e = env_utak();
    utak.insert(utak.end(), e.begin(), e.end());
    Loader l;
    l.utak = std::move(utak);
    l.belepo = kanon(entry);
    l.visit(ENTRY_MODULE, entry, nullptr);
    return std::move(l.modules);
}

vector<SourceModule> load(const fs::path& entry) { return load_from(entry, entry.parent_path()); }

vector<SourceModule> load_with(const fs::path& entry, std::map<fs::path, string> felulirt) {
    FELULIRT = std::move(felulirt);
    struct Torol { ~Torol() { FELULIRT.clear(); } } t;
    return load_from(entry, entry.parent_path());
}
