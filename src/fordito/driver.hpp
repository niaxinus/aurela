// A fordítási folyamat összefogása: forrás → IR → natív bináris (nxcc-vel vagy clang-gal) – a Rust `driver.rs` portja.
// Hiba: StrHiba kivétel (kész, formázott üzenettel).
#pragma once
#include <filesystem>
#include <optional>
#include <string>
#include <utility>
#include <vector>
#include "loader.hpp"

// Optimalizálási profil (az nxcc profiljaival azonos nevek és jelentés).
enum class Profil { Safe, Max, Fast, Size, Debug };
Profil profil_parse(const std::string& s);
const char* profil_nev(Profil p);

// A natív fordítás beállításai.
struct Beallitas {
    Profil profil = Profil::Max;
    bool hordozhato = false;                 // általános x86-64 szint a pontos CPU helyett
    std::optional<std::string> vedett;       // visszafejtés elleni védelem: "on" | "max"
    bool statikus = false;                   // statikus, musl libc-vel szerkesztett bináris
    Beallitas();                             // az AURELA_PROFIL környezeti változóval
};

// A natív kódot előállító fordító.
struct Hatter {
    bool nxcc = false;
    std::string cc;
    static Hatter detect();
    std::string describe() const;
    std::string spirv_cc() const;            // a SPIR-V-hez / BPF-hez mindig clang kell
};

std::string compile_to_ir(const std::filesystem::path& entry);
std::string compile_modules(const std::vector<SourceModule>& modules, const std::filesystem::path& entry);
// `aurela build --cel bpf`: (ELF-objektum, a BPF-re szánt LLVM IR).
std::pair<std::vector<uint8_t>, std::string> compile_bpf_objektum(const std::filesystem::path& entry);
void link(const std::string& ir, const std::filesystem::path& ll_path, const std::filesystem::path& out, const Beallitas& b);
void link_onallo(const std::string& ir, const std::filesystem::path& ll_path, const std::filesystem::path& out);
std::filesystem::path temp_dir();
