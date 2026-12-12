// Az interaktív parancsértelmező (`aurela` argumentum nélkül), a Python `>>>` módjának mintájára (a Rust `repl.rs` portja).
// Hiba: StrHiba.
#pragma once
#include <string>

// Az interaktív mód; ha a bemenet nem terminál (cső), prompt és fejléc nélkül fut.
int repl_futtat(const std::string& verzio);

// Egy bevitel fajtája (a tesztekhez is).
enum class ReplFajta { Hasznalat, Definicio, Utasitas };
struct ReplFajtaEredmeny { ReplFajta fajta; std::string kulcs; };
ReplFajtaEredmeny repl_fajta(const std::string& bevitel);
bool repl_folytatando(const std::string& elso);
int repl_zarojel_melyseg(const std::string& s);
bool repl_kiirhato(const std::string& bevitel);
