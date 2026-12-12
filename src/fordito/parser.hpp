// Parser: tokenek → AST (a Rust `parser.rs` portja). Rekurzív leszálló elemző; hiba: CompileError kivétel.
//
// Precedencia (alacsonytól magasig):
//   or < and < not < összehasonlítás < |> < + - < * / % < egyoperandusú - < hívás
#pragma once
#include <string>
#include <vector>
#include "ast.hpp"
#include "token.hpp"

// A forrás szövegével: az `assert` hibaüzenete idézi a feltétel sorát (üres szöveg is jó).
Module parse_src(std::vector<Token> tokens, const std::string& src);
