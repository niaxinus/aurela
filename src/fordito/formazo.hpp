// Formázó (`aurela fmt`): a Rust `formazo.rs` portja. Hiba: StrHiba.
#pragma once
#include <string>

// A formázott forrás; hiba, ha a forrás nem értelmezhető, vagy a formázás a tokeneket megváltoztatná.
std::string formaz(const std::string& src);
