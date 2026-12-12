// Pozíció és fordítási hiba (a Rust `error.rs` portja). A `Result<T>` helyett kivétel: CompileError.
#pragma once
#include <cstddef>
#include <optional>
#include <string>
#include <vector>

struct Pos {
    size_t line = 0, col = 0;
    Pos() = default;
    Pos(size_t l, size_t c) : line(l), col(c) {}
    bool operator==(const Pos&) const = default;
};

// Fordítási hiba pozícióval és üzenettel.
struct CompileError {
    Pos pos;
    std::string msg;
    // a modul (sorszáma), ha nem az, amelyikben az ellenőrzés éppen jár
    std::optional<size_t> modul;

    CompileError(Pos p, std::string m) : pos(p), msg(std::move(m)) {}

    CompileError modulban(size_t m) && { if (!modul) modul = m; return std::move(*this); }
    CompileError modulban(size_t m) const& { CompileError c = *this; if (!c.modul) c.modul = m; return c; }

    // `fajl.aur:sor:oszlop: hiba: ...`, alatta a hibás sor és egy jelölő.
    std::string render(const std::string& file, const std::string& src) const { return render_as("hiba", file, src); }
    std::string render_as(const std::string& kind, const std::string& file, const std::string& src) const;
    // Display: `sor:oszlop: üzenet`
    std::string display() const { return std::to_string(pos.line) + ":" + std::to_string(pos.col) + ": " + msg; }
};

// UTF-8 kódpontok száma (a Rust `chars().count()`).
size_t utf8_hossz(const std::string& s);

// Szöveges hiba (a Rust `Result<_, String>` hibaága): a betöltő, a függőségkezelő és a driver használja.
struct StrHiba {
    std::string msg;
};

// Hiba és a modul indexe, amelyben keletkezett (a fájlnévhez a hibaüzenetben).
struct ModuleError {
    size_t module;
    CompileError err;
};
