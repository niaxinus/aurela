#include "error.hpp"

size_t utf8_hossz(const std::string& s) {
    size_t n = 0;
    for (unsigned char c : s) if ((c & 0xC0) != 0x80) n++;
    return n;
}

// a Rust `str::lines()`: \n-nél vág, a sor végi \r-t eldobja, a záró üres sort nem számolja
static std::optional<std::string> nth_line(const std::string& src, size_t n) {
    size_t i = 0, idx = 0;
    while (i < src.size()) {
        size_t e = src.find('\n', i);
        size_t end = e == std::string::npos ? src.size() : e;
        if (idx == n) {
            std::string l = src.substr(i, end - i);
            if (!l.empty() && l.back() == '\r') l.pop_back();
            return l;
        }
        idx++;
        if (e == std::string::npos) break;
        i = e + 1;
    }
    return std::nullopt;
}

std::string CompileError::render_as(const std::string& kind, const std::string& file, const std::string& src) const {
    std::string out = file + ":" + std::to_string(pos.line) + ":" + std::to_string(pos.col) + ": " + kind + ": " + msg;
    size_t li = pos.line > 0 ? pos.line - 1 : 0;
    if (auto line = nth_line(src, li)) {
        std::string gutter = std::to_string(pos.line) + " | ";
        out += "\n" + gutter + *line + "\n";
        out += std::string(utf8_hossz(gutter) + (pos.col > 0 ? pos.col - 1 : 0), ' ');
        out += "^";
    }
    return out;
}
