#include "doksi.hpp"
#include <algorithm>
#include <cerrno>
#include <cstring>
#include <fstream>
#include <sstream>
#include "codegen_util.hpp"
#include "error.hpp"
#include "lexer.hpp"
#include "parser.hpp"
#include "szoveg.hpp"

using std::string;
using std::vector;

string doksi_megjegyzes_folotte(const vector<string>& sorok, size_t n) {
    size_t i = n > 0 ? n - 1 : 0;  // az elem sorának indexe
    vector<string> ki;
    while (i > 0) {
        string s = sz_trim(sorok[i - 1]);
        if (!s.empty() && s[0] == '#') {
            string m = s.substr(1);
            ki.push_back(!m.empty() && m[0] == ' ' ? m.substr(1) : m);
        } else if (!s.empty() && s[0] == '@') {
            // a jelölés (@bpf) az elemhez tartozik: átlépjük
        } else break;
        i--;
    }
    std::reverse(ki.begin(), ki.end());
    return sz_join(ki, "\n");
}

static string modul_leirasa(const vector<string>& sorok) {
    vector<string> ki;
    for (auto& s : sorok) {
        string t = sz_trim(s);
        if (t.empty() || t[0] != '#') break;
        string m = t.substr(1);
        ki.push_back(!m.empty() && m[0] == ' ' ? m.substr(1) : m);
    }
    return sz_join(ki, "\n");
}

// Kódrészlet a leírásban: a megjegyzésben behúzott sorok (példák) kódblokkba kerülnek.
static string leiras_md(const string& s) {
    string ki;
    bool kodban = false;
    for (auto& sor : sz_sorok(s)) {
        bool kod = sz_kezdodik(sor, "  ");
        if (kod && !kodban) { ki += "```\n"; kodban = true; }
        else if (!kod && kodban) { ki += "```\n"; kodban = false; }
        ki += kod ? sz_trim_start(sor) : sor;
        ki += '\n';
    }
    if (kodban) ki += "```\n";
    return ki;
}

string doksi_modul(const std::filesystem::path& fajl) {
    std::ifstream f(fajl, std::ios::binary);
    if (!f) throw StrHiba{cat("nem olvasható: ", fajl.string(), ": ", strerror(errno), " (os error ", errno, ")")};
    std::ostringstream ss;
    ss << f.rdbuf();
    string src = ss.str();
    Module m;
    try {
        m = parse_src(lex(src), src);
    } catch (CompileError& e) { throw StrHiba{e.render(fajl.string(), src)}; }
    vector<string> sorok = sz_sorok(src);
    string nev = m.decl ? m.decl->first : fajl.stem().string();
    string ki = cat("## ", m.unsafe_ ? "unsafe modul " : "modul ", nev, "\n\n");
    string leiras = modul_leirasa(sorok);
    if (!leiras.empty()) { ki += leiras_md(leiras); ki += '\n'; }
    auto sor = [&](size_t n) -> string { return n >= 1 && n - 1 < sorok.size() ? sz_trim(sorok[n - 1]) : string(); };
    // egy definíció és behúzott mezősorai (rekord, felsorolt típus)
    auto blokk = [&](size_t n) -> string {
        vector<string> b{sor(n)};
        size_t alap = n - 1 < sorok.size() ? sorok[n - 1].size() - sz_trim_start(sorok[n - 1]).size() : 0;
        size_t i = n;
        while (i < sorok.size()) {
            const string& s = sorok[i];
            if (sz_trim(s).empty() || s.size() - sz_trim_start(s).size() <= alap) break;
            b.push_back("    " + sz_trim(s));
            i++;
        }
        return sz_join(b, "\n");
    };
    string fuggvenyek, tipusok, konstansok;
    for (auto& item : m.items) {
        switch (item.kind) {
            case IK::Function:
                if (item.function.is_public) {
                    fuggvenyek += cat("```\n", sor(item.function.pos.line), "\n```\n");
                    string d = doksi_megjegyzes_folotte(sorok, item.function.pos.line);
                    if (!d.empty()) fuggvenyek += leiras_md(d);
                    fuggvenyek += '\n';
                }
                break;
            case IK::Record:
                if (item.record.is_public) {
                    tipusok += cat("```\n", blokk(item.record.pos.line), "\n```\n");
                    string d = doksi_megjegyzes_folotte(sorok, item.record.pos.line);
                    if (!d.empty()) tipusok += leiras_md(d);
                    tipusok += '\n';
                }
                break;
            case IK::Enum:
                if (item.enum_def.is_public) {
                    tipusok += cat("```\n", blokk(item.enum_def.pos.line), "\n```\n");
                    string d = doksi_megjegyzes_folotte(sorok, item.enum_def.pos.line);
                    if (!d.empty()) tipusok += leiras_md(d);
                    tipusok += '\n';
                }
                break;
            case IK::Const:
                if (item.binding.is_public) {
                    konstansok += cat("- `", sor(item.binding.pos.line), "`\n");
                    string d = doksi_megjegyzes_folotte(sorok, item.binding.pos.line);
                    if (!d.empty()) {
                        for (auto& c : d) if (c == '\n') c = ' ';
                        konstansok += cat("  – ", d, "\n");
                    }
                }
                break;
            default: break;
        }
    }
    if (!tipusok.empty()) ki += cat("### Típusok\n\n", tipusok, "\n");
    if (!konstansok.empty()) ki += cat("### Konstansok\n\n", konstansok, "\n");
    if (!fuggvenyek.empty()) ki += cat("### Függvények\n\n", fuggvenyek, "\n");
    if (tipusok.empty() && konstansok.empty() && fuggvenyek.empty()) ki += "(nincs nyilvános eleme)\n\n";
    return ki;
}
