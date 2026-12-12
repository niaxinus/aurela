// Rekordok értékként: struct másolása a függvénybe és vissza.
#include <cstdio>
#include <vector>
struct Reszecske { double x, y, vx, vy; };
Reszecske leptet(Reszecske p, double dt) {
    p.x = p.x + p.vx * dt;
    p.y = p.y + p.vy * dt;
    if (p.x < 0.0 || p.x > 100.0) p.vx = -p.vx;
    if (p.y < 0.0 || p.y > 100.0) p.vy = -p.vy;
    return p;
}
int main() {
    std::vector<Reszecske> ps;
    for (int i = 0; i < 2000; i++) {
        double f = i;
        ps.push_back({f / 20.0, f / 40.0, 1.0 + f / 500.0, 2.0 - f / 700.0});
    }
    for (int lepes = 0; lepes < 2000; lepes++)
        for (size_t i = 0; i < ps.size(); i++) ps[i] = leptet(ps[i], 0.1);
    double osszeg = 0.0;
    for (auto &p : ps) osszeg += p.x + p.y;
    std::printf("%lld\n", (long long)osszeg);
}
