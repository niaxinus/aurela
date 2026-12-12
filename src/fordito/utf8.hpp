// UTF-8 ↔ kódpont-vektor segédek (a Rust `chars()` megfelelője).
#pragma once
#include <string>
#include <vector>

std::vector<char32_t> utf8_dekod(const std::string& s);
void utf8_hozzafuz(std::string& out, char32_t c);
std::string utf8_kodol(const std::vector<char32_t>& v, size_t from, size_t to);
bool unicode_betu(char32_t c);        // char::is_alphabetic
bool unicode_betu_szam(char32_t c);   // char::is_alphanumeric
