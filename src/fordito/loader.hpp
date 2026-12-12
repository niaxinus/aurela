// Modulbetöltő: a belépő fájlból kiindulva betölti az összes importált modult (a Rust `loader.rs` portja).
//
// - egy fájl = egy modul; `use geo.vektor` → `<gyökér>/geo/vektor.aur`
// - az `io` stb. beépített modul, nincs mögötte fájl; körkörös import nem megengedett
// - az eredmény függőségi sorrendben: minden modul a függőségei után, a belépő az utolsó
// Hiba: StrHiba (kész, megjelenített üzenettel).
#pragma once
#include <filesystem>
#include <map>
#include <string>
#include <vector>
#include "ast.hpp"
#include "error.hpp"

extern const std::vector<std::string> BUILTIN_MODULES;
extern const char* const ENTRY_MODULE;

struct SourceModule {
    std::string name;            // pontokkal elválasztott modulnév; a belépő modulé `main`
    std::filesystem::path file;
    std::string src;
    Module ast;
    std::string render_error(const CompileError& err) const { return err.render(file.string(), src); }
};

std::vector<SourceModule> load(const std::filesystem::path& entry);
// Egyes fájlok szövege a lemez helyett a megadott (a kulcs a fájl kanonikus útja).
std::vector<SourceModule> load_with(const std::filesystem::path& entry, std::map<std::filesystem::path, std::string> felulirt);
std::vector<SourceModule> load_from(const std::filesystem::path& entry, const std::filesystem::path& root);
// A modulok keresési útjai egy fájlhoz: a könyvtára, az aurela.toml utai, az AURELA_UT.
std::vector<std::filesystem::path> keresesi_utak(const std::filesystem::path& fajl);
