// A fájlok a bináris .rodata-jába kerülnek (assembler `.incbin`); az útvonalak a projekt gyökeréhez képest
// értendők (a build.sh onnan fordít).
#include "embed.hpp"

#define BEAGYAZ(nev, fajl) \
    extern "C" const char nev[]; \
    extern "C" const char nev##_vege[]; \
    __asm__(".section .rodata\n.globl " #nev "\n" #nev ":\n.incbin \"" fajl "\"\n.globl " #nev "_vege\n" #nev "_vege:\n.byte 0\n.previous\n")

BEAGYAZ(aur_emb_runtime_h, "src/runtime/aurela_rt.h");
BEAGYAZ(aur_emb_mag_c, "src/runtime/mag.c");
BEAGYAZ(aur_emb_async_c, "src/runtime/async.c");
BEAGYAZ(aur_emb_io_c, "src/runtime/io.c");
BEAGYAZ(aur_emb_gpu_c, "src/runtime/gpu.c");
BEAGYAZ(aur_emb_par_c, "src/runtime/par.c");
BEAGYAZ(aur_emb_memoria_c, "src/runtime/memoria.c");
BEAGYAZ(aur_emb_bpf_c, "src/runtime/bpf.c");
BEAGYAZ(aur_emb_halo_c, "src/runtime/halo.c");
BEAGYAZ(aur_emb_onallo_c, "src/runtime/onallo.c");
BEAGYAZ(aur_emb_nyelv_md, "docs/nyelv.md");
BEAGYAZ(aur_emb_bevezeto_md, "docs/bevezeto.md");

#define HOZZAFER(fv, nev) std::string_view fv() { return std::string_view(nev, (size_t)(nev##_vege - nev)); }

HOZZAFER(emb_runtime_h, aur_emb_runtime_h)
HOZZAFER(emb_mag_c, aur_emb_mag_c)
HOZZAFER(emb_async_c, aur_emb_async_c)
HOZZAFER(emb_io_c, aur_emb_io_c)
HOZZAFER(emb_gpu_c, aur_emb_gpu_c)
HOZZAFER(emb_par_c, aur_emb_par_c)
HOZZAFER(emb_memoria_c, aur_emb_memoria_c)
HOZZAFER(emb_bpf_c, aur_emb_bpf_c)
HOZZAFER(emb_halo_c, aur_emb_halo_c)
HOZZAFER(emb_onallo_c, aur_emb_onallo_c)
HOZZAFER(emb_nyelv_md, aur_emb_nyelv_md)
HOZZAFER(emb_bevezeto_md, aur_emb_bevezeto_md)
