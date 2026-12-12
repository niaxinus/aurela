// Lexer: forrásszöveg → tokenek (a Rust `lexer.rs` portja). Hiba esetén CompileError kivétel.
#pragma once
#include <string>
#include <vector>
#include "token.hpp"

std::vector<Token> lex(const std::string& src);
// Állhat-e atom a következő helyen (az előző token nem zárhat operandust).
bool atom_johet(const std::vector<Token>& tokens);
// Zárhat-e operandust a token (név, literál, záró zárójel).
bool operandus_vege(const TokenKind& k);
