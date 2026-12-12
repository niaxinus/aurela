// Az `aurela.toml` beolvasása: a modulok további keresési útjai és a függőségek (a Rust `fuggoseg.rs` portja).
//
//   utak = ["konyvtar"]
//   [fuggosegek]
//   json = { ut = "../json" }
//   kivonat = { git = "https://example.org/kivonat.git" }
//   ed25519 = { git = "https://example.org/ed.git", ref = "v1.2" }
#pragma once
#include <filesystem>
#include <map>
#include <optional>
#include <string>
#include <vector>
#include "error.hpp"

struct Forras {
    bool git = false;
    std::filesystem::path ut;          // helyi út
    std::string url;                   // git
    std::optional<std::string> ref;    // git
    bool operator==(const Forras&) const = default;
};

struct FuggProjekt {
    std::vector<std::filesystem::path> utak;
    std::vector<std::pair<std::string, Forras>> fuggosegek;
};

// None (nullopt): nincs aurela.toml a könyvtárban. Hiba: StrHiba.
std::optional<FuggProjekt> toml_olvas(const std::filesystem::path& dir);

// A belépő fájl könyvtárából felfelé keresett `aurela.toml` szerinti további keresési utak
// (a függőségekével együtt). `frissit`: a git-függőségek újrafeloldása (`aurela frissit`).
std::vector<std::filesystem::path> fugg_keresesi_utak(const std::filesystem::path& root, bool frissit);
