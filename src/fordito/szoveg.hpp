// Kis szövegsegédek (a Rust `str` metódusainak megfelelői; az ASCII-szóközök szerint).
#pragma once
#include <string>
#include <string_view>
#include <vector>

inline bool sz_szokoz(unsigned char c) { return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\v' || c == '\f'; }
inline std::string sz_trim_start(const std::string& s) { size_t i = 0; while (i < s.size() && sz_szokoz(s[i])) i++; return s.substr(i); }
inline std::string sz_trim_end(const std::string& s) { size_t n = s.size(); while (n > 0 && sz_szokoz(s[n - 1])) n--; return s.substr(0, n); }
inline std::string sz_trim(const std::string& s) { return sz_trim_start(sz_trim_end(s)); }
inline bool sz_kezdodik(const std::string& s, std::string_view p) { return s.size() >= p.size() && s.compare(0, p.size(), p) == 0; }
inline bool sz_vegzodik(const std::string& s, std::string_view p) { return s.size() >= p.size() && s.compare(s.size() - p.size(), p.size(), p) == 0; }
// `str::lines`: \n vagy \r\n választja el a sorokat; a záró üres sor nem számít.
inline std::vector<std::string> sz_sorok(const std::string& s) {
    std::vector<std::string> ki;
    size_t i = 0;
    while (i < s.size()) {
        size_t j = s.find('\n', i);
        std::string l = s.substr(i, j == std::string::npos ? std::string::npos : j - i);
        if (!l.empty() && l.back() == '\r') l.pop_back();
        ki.push_back(std::move(l));
        if (j == std::string::npos) break;
        i = j + 1;
    }
    return ki;
}
inline std::string sz_join(const std::vector<std::string>& v, const std::string& sep) {
    std::string r;
    for (size_t i = 0; i < v.size(); i++) { if (i) r += sep; r += v[i]; }
    return r;
}
