// A `bit` modul műveletei LLVM IR-ként (a Rust `bitops.rs` portja). A CPU- és a GPU-kódgenerátor is ezt
// használja. Minden művelet 64 bites egészen dolgozik, és minden bemenetre jól definiált.
#pragma once
#include <functional>
#include <optional>
#include <string>
#include <utility>
#include <vector>

enum class BitOp { Es, Vagy, Kizaro, Nem, Balra, Jobbra, JobbraElojeles, ForgatBalra, ForgatJobbra,
                   Szamol, Van, Beallit, Torol, Valt, Maszk };

inline const char* CTPOP_DECL = "declare i64 @llvm.ctpop.i64(i64)";

// Kibocsátja a műveletet; `fresh` új regiszternevet ad, a sorok az `out`-ba kerülnek.
std::string bitop_emit(BitOp op, const std::vector<std::string>& a, const std::function<std::string()>& fresh, std::string& out);
// A `bit` modul függvényei: (művelet, paraméterek száma).
std::optional<std::pair<BitOp, size_t>> bitop_lookup(const std::string& name);
