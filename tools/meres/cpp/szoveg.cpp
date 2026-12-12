// Stringek: összefűzés, darabolás, keresés, nagybetűsítés (UTF-8, mint az Aurelában), csere.
#include <clocale>
#include <cstdio>
#include <cwctype>
#include <string>
#include <vector>
static std::string levag(const std::string &s) {
    size_t a = s.find_first_not_of(" \t\r\n"), b = s.find_last_not_of(" \t\r\n");
    return a == std::string::npos ? "" : s.substr(a, b - a + 1);
}
static std::vector<std::string> darabol(const std::string &s, const std::string &sep) {
    std::vector<std::string> v;
    size_t i = 0, j;
    while ((j = s.find(sep, i)) != std::string::npos) { v.push_back(s.substr(i, j - i)); i = j + sep.size(); }
    v.push_back(s.substr(i));
    return v;
}
static size_t karakterek(const std::string &s) {  // a len() karakterszámot ad
    size_t n = 0;
    for (unsigned char c : s) n += (c & 0xC0) != 0x80;
    return n;
}
static std::string nagybetus(const std::string &s) {
    std::mbstate_t st{};
    std::wstring w(s.size(), L'\0');
    const char *p = s.c_str();
    w.resize(std::mbsrtowcs(&w[0], &p, w.size(), &st));
    for (auto &c : w) c = std::towupper(c);
    std::string ki(w.size() * 4, '\0');
    const wchar_t *q = w.c_str();
    st = {};
    ki.resize(std::wcsrtombs(&ki[0], &q, ki.size(), &st));
    return ki;
}
static size_t keres(const std::string &s, const std::string &m) {  // karakterindex, mint az Aurelában
    size_t i = s.find(m);
    return i == std::string::npos ? (size_t)-1 : karakterek(s.substr(0, i));
}
static std::string osszefuz(const std::vector<std::string> &v, const std::string &sep) {
    std::string s;
    for (size_t i = 0; i < v.size(); i++) { if (i) s += sep; s += v[i]; }
    return s;
}
static std::string csere(std::string s, const std::string &a, const std::string &b) {
    for (size_t i = 0; (i = s.find(a, i)) != std::string::npos; i += b.size()) s.replace(i, a.size(), b);
    return s;
}
int main() {
    std::setlocale(LC_ALL, "C.UTF-8");
    std::vector<std::string> szavak = {"árvíz", "tűrő", "tükör", "fúró", "gép", "alma", "körte"};
    long long hossz = 0, talalat = 0;
    for (int kor = 0; kor < 150000; kor++) {
        std::string sor;
        for (auto &sz : szavak) sor = sor + sz + " ";
        auto reszek = darabol(levag(sor), " ");
        hossz += reszek.size() + karakterek(nagybetus(sor));
        if (sor.find("tükör") != std::string::npos && (long long)keres(sor, "gép") > 0) talalat++;
        hossz += karakterek(csere(osszefuz(reszek, "-"), "-", "+"));
    }
    std::printf("%lld\n%lld\n", hossz, talalat);
}
