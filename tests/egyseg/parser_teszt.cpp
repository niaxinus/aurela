// Végigparse-olja a megadott .aur fájlokat; hiba esetén kiírja a `# hiba:`-formájú üzenetet.
#include <cstdio>
#include <fstream>
#include <sstream>
#include "lexer.hpp"
#include "parser.hpp"
int main(int argc, char** argv) {
    int ok = 0, bad = 0;
    for (int i = 1; i < argc; i++) {
        std::ifstream f(argv[i]); std::stringstream ss; ss << f.rdbuf(); std::string src = ss.str();
        try { parse_src(lex(src), src); ok++; }
        catch (CompileError& e) { bad++; printf("%s\t%zu:%zu: %s\n", argv[i], e.pos.line, e.pos.col, e.msg.c_str()); }
    }
    fprintf(stderr, "ok=%d hiba=%d\n", ok, bad);
}
