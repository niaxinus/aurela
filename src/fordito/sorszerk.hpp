// Sorszerkesztő az interaktív módhoz (termios-szal): kurzormozgatás, előzmények (`~/.aurela_elozmeny`),
// a szokásos readline-billentyűk. A Rust `sorszerk.rs` portja.
#pragma once
#include <string>
#include <vector>

enum class SorEredmeny { Kesz, Megszakitva, Vege };

struct Sor {
    SorEredmeny eredmeny = SorEredmeny::Vege;
    std::string szoveg;   // Kesz esetén
};

class Sorszerk {
public:
    Sorszerk();
    // Egy sor beolvasása; `elotolt` a kezdő tartalom (pl. a blokk behúzása).
    Sor olvas(const std::string& prompt, const std::string& elotolt);
private:
    std::vector<std::string> elozmeny_;
    std::string fajl_;
    void felvesz(const std::string& sor);
    void lapoz(bool fel, size_t& hely, std::vector<char32_t>& mentett, std::vector<char32_t>& sor, size_t& kurzor);
};
