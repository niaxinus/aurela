// Dokumentáció-generátor (`aurela doksi <fájl | könyvtár>`): a modulok nyilvános felülete Markdownban (a Rust `doksi.rs`).
#pragma once
#include <filesystem>
#include <string>
#include <vector>

// Az `n`. sor (1-től) fölötti összefüggő megjegyzéssorok szövege (a `#` és egy szóköz nélkül).
std::string doksi_megjegyzes_folotte(const std::vector<std::string>& sorok, size_t n);
// Egy modul leírása Markdownban. Hiba: StrHiba.
std::string doksi_modul(const std::filesystem::path& fajl);
