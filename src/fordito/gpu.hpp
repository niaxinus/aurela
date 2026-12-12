// GPU-támogatás (a Rust `gpu.rs` portja). Egyelőre: ellenőrzés és a típusos fa bejárója;
// a kernelgenerálás (`emit`) a kódgenerátorral együtt készül.
#pragma once
#include <functional>
#include <string>
#include "kepesseg.hpp"
#include "tast.hpp"

// A GPU-n / párhuzamosan futtatandó függvény szimbóluma (lambda vagy nevesített függvény).
const std::string& kernel_symbol(const TExpr& func);
// Hiba: ModuleError kivétel.
void gpu_validate(const TProgram& p, const KepTabla& tabla);
void parhuzamos_validate(const TProgram& p, const KepTabla& tabla);
// Bejárja az utasításban / kifejezésben előforduló összes kifejezést (előbb a szülőt, aztán a gyerekeket).
void visit_stmt(const TStmt& s, const std::function<void(const TExpr&)>& f);
void visit_expr(const TExpr& e, const std::function<void(const TExpr&)>& f);

// ---- SPIR-V háttér (a kódgenerátor hívja) ----
// Egy `gpu.map` / `gpu.reduce` / `gpu.zip` hívási hely.
struct Site {
    GpuOp op = GpuOp::Map;
    std::string func;
    Ty elem;
    Ty elem2;  // zip: a második lista elemtípusa (egyébként azonos az elemtípussal)
    Ty out;    // map: az eredményelem típusa; reduce: azonos az elemtípussal
};
struct GpuOutput {
    std::string ir;
    std::vector<bool> uses_f64;  // helyenként: használ-e 64 bites lebegőpontos számot
};
std::string gpu_kernel_name(size_t index);
GpuOutput gpu_emit(const TProgram& p, const std::vector<Site>& sites);
