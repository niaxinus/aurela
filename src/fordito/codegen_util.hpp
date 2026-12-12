// Kis segédek a kódgenerátor szöveges kibocsátásához (a Rust `format!` helyett).
#pragma once
#include <string>
#include <string_view>
#include <cstdint>

inline std::string to_s(const std::string& s) { return s; }
inline std::string to_s(std::string_view s) { return std::string(s); }
inline std::string to_s(const char* s) { return s; }
inline std::string to_s(char c) { return std::string(1, c); }
inline std::string to_s(bool b) { return b ? "true" : "false"; }
template <class T, std::enable_if_t<std::is_integral_v<T> && !std::is_same_v<T, bool> && !std::is_same_v<T, char>, int> = 0>
std::string to_s(T v) { return std::to_string(v); }
inline std::string to_s(__int128 v) {
    if (v == 0) return "0";
    bool neg = v < 0;
    unsigned __int128 u = neg ? -(unsigned __int128)v : (unsigned __int128)v;
    std::string s;
    while (u) { s += (char)('0' + (int)(u % 10)); u /= 10; }
    if (neg) s += '-';
    return std::string(s.rbegin(), s.rend());
}
template <class... A> std::string cat(const A&... a) { std::string r; ((r += to_s(a)), ...); return r; }
