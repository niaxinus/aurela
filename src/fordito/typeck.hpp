// Típusellenőrzés és névfeloldás: modulok AST-je → egyetlen típusos program (a Rust `typeck.rs` portja).
#pragma once
#include <string>
#include <utility>
#include <vector>
#include "loader.hpp"
#include "tast.hpp"

// RtCall: az eredmény 64 bites mintaként jön vissza (pl. tetszőleges típusú szótárérték).
inline constexpr uint32_t RET_BITS = 1u << 31;
// A rendszer modul jelzéskonstansai (Linux, x86-64).
extern const std::vector<std::pair<const char*, int64_t>> JELZESEK;
// A bpf modul konstansai: az XDP-program döntései.
extern const std::vector<std::pair<const char*, int64_t>> BPF_KONSTANSOK;

// A modulok függőségi sorrendben érkeznek (a belépő modul az utolsó). Hiba: ModuleError.
TProgram check(const std::vector<SourceModule>& modules);
// `kell_main`: a belépő modulnak kell-e main függvény (a `--cel bpf` fordításnál nem kell).
TProgram check_cel(const std::vector<SourceModule>& modules, bool kell_main);
