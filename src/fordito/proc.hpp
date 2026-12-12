// Külső program futtatása kimenet-gyűjtéssel (a Rust `std::process::Command::output` megfelelője).
#pragma once
#include <string>
#include <vector>

struct ProcKimenet {
    bool indult = false;     // false: az exec nem sikerült (hiba: `hiba`)
    std::string hiba;        // az indítási hiba szövege (strerror)
    int errno_kod = 0;       // az indítási hiba errno-ja
    int kod = -1;            // kilépési kód (jelzéssel végződésnél -1)
    std::string out, err;
    bool sikeres() const { return indult && kod == 0; }
};

// args[0] a program (PATH-ban keresve). `stdin_adat`: ha meg van adva, a program bemenete.
// `cwd`: ha meg van adva, a program ebben a könyvtárban indul.
ProcKimenet proc_futtat(const std::vector<std::string>& args, const std::string* stdin_adat = nullptr, const std::string* cwd = nullptr);
// A program a saját be- / kimenetünkön fut (a Rust `Command::status`); -2: nem indítható (hiba a `hiba`-ban), -1: jelzés végzett vele.
int proc_status(const std::vector<std::string>& args, std::string* hiba = nullptr, int* errno_kod = nullptr);
