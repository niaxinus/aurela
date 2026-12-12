// Betölti a megadott belépő fájlokat; kiírja a modulsorrendet vagy a hibát.
#include <cstdio>
#include "loader.hpp"
int main(int argc, char** argv) {
    int ok = 0, bad = 0;
    for (int i = 1; i < argc; i++) {
        try {
            auto m = load(argv[i]);
            ok++;
            if (getenv("MUTAT")) { printf("%s:", argv[i]); for (auto& x : m) printf(" %s", x.name.c_str()); printf("\n"); }
        } catch (StrHiba& e) { bad++; printf("%s\t%s\n", argv[i], e.msg.c_str()); }
    }
    fprintf(stderr, "ok=%d hiba=%d\n", ok, bad);
}
