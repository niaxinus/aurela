#include "utf8.hpp"
#include <clocale>
#include <cwctype>

std::vector<char32_t> utf8_dekod(const std::string& s) {
    std::vector<char32_t> v;
    size_t i = 0, n = s.size();
    while (i < n) {
        unsigned char c = s[i];
        char32_t cp; int len;
        if (c < 0x80) { cp = c; len = 1; }
        else if ((c >> 5) == 6) { cp = c & 0x1F; len = 2; }
        else if ((c >> 4) == 14) { cp = c & 0x0F; len = 3; }
        else if ((c >> 3) == 30) { cp = c & 0x07; len = 4; }
        else { cp = 0xFFFD; len = 1; }
        for (int k = 1; k < len && i + k < n; k++) cp = (cp << 6) | (s[i + k] & 0x3F);
        v.push_back(cp);
        i += len;
    }
    return v;
}

void utf8_hozzafuz(std::string& o, char32_t c) {
    if (c < 0x80) o += (char)c;
    else if (c < 0x800) { o += (char)(0xC0 | (c >> 6)); o += (char)(0x80 | (c & 0x3F)); }
    else if (c < 0x10000) { o += (char)(0xE0 | (c >> 12)); o += (char)(0x80 | ((c >> 6) & 0x3F)); o += (char)(0x80 | (c & 0x3F)); }
    else { o += (char)(0xF0 | (c >> 18)); o += (char)(0x80 | ((c >> 12) & 0x3F)); o += (char)(0x80 | ((c >> 6) & 0x3F)); o += (char)(0x80 | (c & 0x3F)); }
}

std::string utf8_kodol(const std::vector<char32_t>& v, size_t from, size_t to) {
    std::string o;
    for (size_t i = from; i < to && i < v.size(); i++) utf8_hozzafuz(o, v[i]);
    return o;
}

static void nyelv() {
    static bool kesz = false;
    if (!kesz) { kesz = true; if (!setlocale(LC_CTYPE, "C.UTF-8")) setlocale(LC_CTYPE, "en_US.UTF-8"); }
}

bool unicode_betu(char32_t c) {
    if (c < 0x80) return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z');
    nyelv();
    return iswalpha((wint_t)c) != 0;
}

bool unicode_betu_szam(char32_t c) {
    if (c < 0x80) return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9');
    nyelv();
    return iswalnum((wint_t)c) != 0;
}
