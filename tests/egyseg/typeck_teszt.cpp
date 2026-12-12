// Betölti és típusellenőrzi a megadott belépő fájlokat; a hibát úgy írja ki, ahogy a fordító (stderr).
// Kimenet soronként: "<fájl>\tOK" vagy a hiba a stderr-re, előtte "<fájl>\tHIBA" a stdout-ra.
#include <cstdio>
#include "loader.hpp"
#include "typeck.hpp"
int main(int argc, char** argv) {
    int ok = 0, bad = 0;
    for (int i = 1; i < argc; i++) {
        std::vector<SourceModule> mods;
        try {
            mods = load(argv[i]);
        } catch (StrHiba& e) { bad++; printf("%s\tHIBA\n", argv[i]); fprintf(stderr, "%s\n", e.msg.c_str()); continue; }
        try {
            (void)check_cel(mods, !(getenv("NOMAIN") && *getenv("NOMAIN")));
            ok++;
            printf("%s\tOK\n", argv[i]);
        } catch (ModuleError& e) {
            bad++;
            printf("%s\tHIBA\n", argv[i]);
            fprintf(stderr, "%s\n", mods[e.module].render_error(e.err).c_str());
        } catch (CompileError& e) {
            bad++;
            printf("%s\tHIBA\n", argv[i]);
            fprintf(stderr, "(modul nélküli hiba) %s\n", e.display().c_str());
        }
        fflush(stdout);
    }
    fprintf(stderr, "ok=%d hiba=%d\n", ok, bad);
}
