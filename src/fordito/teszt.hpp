// `aurela teszt`: a forrásban lévő `test "név"` blokkok lefordítása és futtatása (a Rust `teszt.rs`).
#pragma once
#include <filesystem>
#include <optional>
#include <string>
#include <vector>
#include "driver.hpp"

struct TesztEredmeny {
    size_t sikeres = 0;
    size_t hibas = 0;
};

// A célok (fájlok és könyvtárak) tesztjeinek futtatása. Hiba: StrHiba.
TesztEredmeny teszt_futtat(const std::vector<std::filesystem::path>& celok, const std::optional<std::string>& szuro, const Beallitas& b);
