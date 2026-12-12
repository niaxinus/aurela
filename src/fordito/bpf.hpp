// BPF-cél (a Rust `bpf.rs` portja): BPF-re szánt LLVM IR, az ELF-objektum olvasása, a natív programba ágyazott tábla.
#pragma once
#include <array>
#include <cstdint>
#include <string>
#include <utility>
#include <vector>
#include "tast.hpp"

// Az áthelyezés célja nem map, hanem az `Objektum::mezok` egy eleme.
inline constexpr uint32_t MEZO_JEL = 0x80000000u;

// Egy lefordított BPF-program: az utasítások (8 bájtosak) és az áthelyezések (utasítás sorszáma, map sorszáma).
struct ProgKod {
    std::vector<uint8_t> kod;
    std::vector<std::pair<uint32_t, uint32_t>> athelyezes;
    std::vector<std::array<uint32_t, 2>> func_info;
    std::vector<std::array<uint32_t, 4>> line_info;
};

// A lefordított objektum: a programok és a közös BTF.
struct Objektum {
    std::vector<ProgKod> programok;
    std::vector<uint8_t> btf;
    std::vector<std::string> mezok;
};

std::string bpf_szekcio(size_t index);
uint32_t bpf_map_meret(const Ty& t);
std::string bpf_emit(const TProgram& p);
// Hiba: StrHiba kivétel.
Objektum bpf_objektum(const std::vector<uint8_t>& elf, size_t programszam);
std::string bpf_tabla_ir(const TProgram& p, const Objektum& obj);
