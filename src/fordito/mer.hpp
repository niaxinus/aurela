// `aurela mer`: mérőkészlet (a Rust `mer.rs` portja). Hiba: StrHiba.
#pragma once
#include <filesystem>
#include <optional>
#include <string>
#include <vector>
#include "driver.hpp"

struct MerParameterek {
    std::vector<std::filesystem::path> celok;
    size_t ismetles = 5;
    std::optional<std::filesystem::path> ment, osszevet;
    std::optional<std::string> fordito;       // másik aurela fordító, amellyel a programok fordulnak
    std::vector<std::string> kapcsolok;       // a parancssori fordítási kapcsolók, a másik fordítónak továbbadva
    bool cpp = false;                         // a C++ pár (`<könyvtár>/cpp/<név>.cpp`) mérése is
};

// Visszaadja, hány program lett a küszöbnél jobban lassabb az alapnál.
size_t mer_futtat(const MerParameterek& p, const Beallitas& b);
