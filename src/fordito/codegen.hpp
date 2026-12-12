// Kódgenerálás: típusos AST → szöveges LLVM IR (a Rust `codegen.rs` portja).
#pragma once
#include <optional>
#include <string>
#include "tast.hpp"

struct Generated {
    std::string cpu;
    std::optional<std::string> gpu;
};
Generated generate(const TProgram& program, const std::string& source_name);
