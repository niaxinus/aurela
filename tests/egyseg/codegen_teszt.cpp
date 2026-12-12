// Betölti, típusellenőrzi és lefordítja a belépő fájlt LLVM IR-ré (stdout) – a `aurela ir` megfelelője.
// Használat: codegen_teszt <fájl.aur>; hiba esetén a stderr-re ír, kilépési kód 1.
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <sstream>
#include "bpf.hpp"
#include "codegen.hpp"
#include "loader.hpp"
#include "proc.hpp"
#include "typeck.hpp"
int main(int argc, char** argv) {
    if (argc < 2) return 2;
    std::vector<SourceModule> mods;
    try {
        mods = load(argv[1]);
        TProgram p = check(mods);
        Generated g = generate(p, std::filesystem::path(argv[1]).filename().string());
        std::string ir = g.cpu;
        if (!p.bpf_programok.empty() && !g.gpu) {
            std::string b = bpf_emit(p);
            if (const char* d = getenv("AURELA_BPF_IR")) { std::ofstream(std::string(d) + "/bpf.ll") << b; }
            std::string ll = "/tmp/codegen_teszt_bpf.ll", o = "/tmp/codegen_teszt_bpf.o";
            { std::ofstream(ll) << b; }
            std::string cc = getenv("AURELA_CC") ? getenv("AURELA_CC") : "clang";
            auto r = proc_futtat({cc, "--target=bpf", "-mcpu=v3", "-O2", "-g", "-c", "-x", "ir", ll, "-o", o});
            if (!r.sikeres()) { fprintf(stderr, "bpf fordítás hiba: %s\n", r.err.c_str()); return 1; }
            std::ifstream f(o, std::ios::binary);
            std::ostringstream ss; ss << f.rdbuf();
            std::string raw = ss.str();
            std::vector<uint8_t> elf(raw.begin(), raw.end());
            Objektum obj = bpf_objektum(elf, p.bpf_programok.size());
            ir += bpf_tabla_ir(p, obj);
        }
        fwrite(ir.data(), 1, ir.size(), stdout);
        if (g.gpu) {
            // a GPU-IR-t a referencia az AURELA_GPU_IR könyvtárba menti (gpu.ll); mi ugyanoda írjuk
            if (const char* d = getenv("AURELA_GPU_IR")) {
                FILE* f = fopen((std::string(d) + "/gpu.ll").c_str(), "w");
                if (f) { fwrite(g.gpu->data(), 1, g.gpu->size(), f); fclose(f); }
            }
            return 3;
        }
        return 0;
    } catch (StrHiba& e) { fprintf(stderr, "%s\n", e.msg.c_str()); return 1; }
    catch (ModuleError& e) { fprintf(stderr, "%s\n", mods[e.module].render_error(e.err).c_str()); return 1; }
    catch (CompileError& e) { fprintf(stderr, "(modul nélküli hiba) %s\n", e.display().c_str()); return 1; }
}
