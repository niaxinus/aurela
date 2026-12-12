#include "sorszerk.hpp"
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <iostream>
#include <sstream>
#include <termios.h>
#include <unistd.h>
#include "szoveg.hpp"
#include "utf8.hpp"

using std::string;
using std::vector;

namespace {

const size_t ELOZMENY_MAX = 1000;

// Nyers mód a beolvasás idejére; a végén visszaáll.
struct Nyers {
    termios regi{};
    bool aktiv = false;
    Nyers() {
        if (tcgetattr(0, &regi) != 0) return;
        termios uj = regi;
        uj.c_lflag &= ~(ICANON | ECHO | ISIG | IEXTEN);
        uj.c_iflag &= ~(ICRNL | IXON);
        uj.c_cc[VMIN] = 1;
        uj.c_cc[VTIME] = 0;
        if (tcsetattr(0, TCSANOW, &uj) != 0) return;
        aktiv = true;
    }
    ~Nyers() { if (aktiv) tcsetattr(0, TCSANOW, &regi); }
};

int bajt() {
    unsigned char b;
    return read(0, &b, 1) == 1 ? b : -1;
}

// Egy UTF-8 karakter a már beolvasott első bájttal; 0xFFFFFFFF, ha érvénytelen.
char32_t karakter(int elso) {
    int n;
    if (elso <= 0x7f) return (char32_t)elso;
    else if (elso >= 0xc0 && elso <= 0xdf) n = 1;
    else if (elso >= 0xe0 && elso <= 0xef) n = 2;
    else if (elso >= 0xf0 && elso <= 0xf7) n = 3;
    else return 0xFFFFFFFF;
    string v(1, (char)elso);
    for (int i = 0; i < n; i++) { int b = bajt(); if (b < 0) return 0xFFFFFFFF; v += (char)b; }
    auto d = utf8_dekod(v);
    return d.size() == 1 ? d[0] : 0xFFFFFFFF;
}

void kiir(const string& s) { fwrite(s.data(), 1, s.size(), stdout); fflush(stdout); }

void rajzol(const string& prompt, const vector<char32_t>& sor, size_t kurzor) {
    string ki = "\r" + prompt + utf8_kodol(sor, 0, sor.size()) + "\x1b[K";
    size_t hatra = sor.size() - kurzor;
    if (hatra > 0) ki += "\x1b[" + std::to_string(hatra) + "D";
    kiir(ki);
}

}  // namespace

Sorszerk::Sorszerk() {
    if (const char* h = getenv("HOME")) {
        fajl_ = string(h) + "/.aurela_elozmeny";
        std::ifstream in(fajl_, std::ios::binary);
        if (in) { std::ostringstream ss; ss << in.rdbuf(); elozmeny_ = sz_sorok(ss.str()); }
    }
}

void Sorszerk::felvesz(const string& sor) {
    if (sz_trim(sor).empty() || (!elozmeny_.empty() && elozmeny_.back() == sor)) return;
    elozmeny_.push_back(sor);
    if (elozmeny_.size() > ELOZMENY_MAX) elozmeny_.erase(elozmeny_.begin());
    if (!fajl_.empty()) {
        std::ofstream out(fajl_, std::ios::binary | std::ios::trunc);
        out << sz_join(elozmeny_, "\n") << "\n";
    }
}

void Sorszerk::lapoz(bool fel, size_t& hely, vector<char32_t>& mentett, vector<char32_t>& sor, size_t& kurzor) {
    size_t n = elozmeny_.size();
    if (fel) {
        if (hely == 0) return;
        if (hely == n) mentett = sor;
        hely--;
        sor = utf8_dekod(elozmeny_[hely]);
    } else {
        if (hely >= n) return;
        hely++;
        sor = hely == n ? mentett : utf8_dekod(elozmeny_[hely]);
    }
    kurzor = sor.size();
}

Sor Sorszerk::olvas(const string& prompt, const string& elotolt) {
    Nyers nyers;
    if (!nyers.aktiv) {
        // nem terminál: sima olvasás
        kiir(prompt);
        string s;
        if (!std::getline(std::cin, s)) return {SorEredmeny::Vege, ""};
        while (!s.empty() && (s.back() == '\n' || s.back() == '\r')) s.pop_back();
        return {SorEredmeny::Kesz, s};
    }
    vector<char32_t> sor = utf8_dekod(elotolt);
    size_t kurzor = sor.size();
    size_t hely = elozmeny_.size();  // az előzményben; size() = az éppen szerkesztett sor
    vector<char32_t> mentett;
    rajzol(prompt, sor, kurzor);
    while (true) {
        int b = bajt();
        if (b < 0) { kiir("\r\n"); return {SorEredmeny::Vege, ""}; }
        switch (b) {
            case '\r': case '\n': {
                kiir("\r\n");
                string s = utf8_kodol(sor, 0, sor.size());
                felvesz(s);
                return {SorEredmeny::Kesz, s};
            }
            case 3: kiir("^C\r\n"); return {SorEredmeny::Megszakitva, ""};
            case 4:
                if (sor.empty()) { kiir("\r\n"); return {SorEredmeny::Vege, ""}; }
                if (kurzor < sor.size()) sor.erase(sor.begin() + kurzor);
                break;
            case 127: case 8:
                if (kurzor > 0) { kurzor--; sor.erase(sor.begin() + kurzor); }
                break;
            case '\t':
                for (int i = 0; i < 4; i++) { sor.insert(sor.begin() + kurzor, U' '); kurzor++; }
                break;
            case 1: kurzor = 0; break;
            case 5: kurzor = sor.size(); break;
            case 2: kurzor = kurzor > 0 ? kurzor - 1 : 0; break;
            case 6: kurzor = std::min(kurzor + 1, sor.size()); break;
            case 11: sor.resize(kurzor); break;
            case 21: sor.erase(sor.begin(), sor.begin() + kurzor); kurzor = 0; break;
            case 23: {
                size_t i = kurzor;
                while (i > 0 && sor[i - 1] == ' ') i--;
                while (i > 0 && sor[i - 1] != ' ') i--;
                sor.erase(sor.begin() + i, sor.begin() + kurzor);
                kurzor = i;
                break;
            }
            case 12: kiir("\x1b[H\x1b[2J"); break;
            case 16: case 14: lapoz(b == 16, hely, mentett, sor, kurzor); break;
            case 0x1b: {
                int b1 = bajt();
                if (b1 < 0) continue;
                if (b1 != '[' && b1 != 'O') continue;
                string param;
                int veg;
                while (true) {
                    int c = bajt();
                    if (c < 0) { veg = 0; break; }
                    if ((c >= '0' && c <= '9') || c == ';') param += (char)c;
                    else { veg = c; break; }
                }
                if (veg == 'A') lapoz(true, hely, mentett, sor, kurzor);
                else if (veg == 'B') lapoz(false, hely, mentett, sor, kurzor);
                else if (veg == 'C' && param.empty()) kurzor = std::min(kurzor + 1, sor.size());
                else if (veg == 'D' && param.empty()) kurzor = kurzor > 0 ? kurzor - 1 : 0;
                else if (veg == 'C') {
                    while (kurzor < sor.size() && sor[kurzor] == ' ') kurzor++;
                    while (kurzor < sor.size() && sor[kurzor] != ' ') kurzor++;
                } else if (veg == 'D') {
                    while (kurzor > 0 && sor[kurzor - 1] == ' ') kurzor--;
                    while (kurzor > 0 && sor[kurzor - 1] != ' ') kurzor--;
                } else if (veg == 'H') kurzor = 0;
                else if (veg == 'F') kurzor = sor.size();
                else if (veg == '~' && (param == "1" || param == "7")) kurzor = 0;
                else if (veg == '~' && (param == "4" || param == "8")) kurzor = sor.size();
                else if (veg == '~' && param == "3") { if (kurzor < sor.size()) sor.erase(sor.begin() + kurzor); }
                break;
            }
            default:
                if (b >= 0x20) {
                    char32_t c = karakter(b);
                    if (c != 0xFFFFFFFF) { sor.insert(sor.begin() + kurzor, c); kurzor++; }
                }
                break;
        }
        rajzol(prompt, sor, kurzor);
    }
}
