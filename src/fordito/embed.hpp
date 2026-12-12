// A fordítóba ágyazott fájlok: a futtatókörnyezet (C) és a dokumentáció (a Rust `include_str!` megfelelője).
#pragma once
#include <string_view>

std::string_view emb_runtime_h();
std::string_view emb_mag_c();
std::string_view emb_async_c();
std::string_view emb_io_c();
std::string_view emb_gpu_c();
std::string_view emb_par_c();
std::string_view emb_memoria_c();
std::string_view emb_bpf_c();
std::string_view emb_halo_c();
std::string_view emb_onallo_c();
std::string_view emb_nyelv_md();
std::string_view emb_bevezeto_md();
