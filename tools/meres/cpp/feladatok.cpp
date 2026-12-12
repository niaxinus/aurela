// Aszinkron feladatok: sok rövid feladat std::async-kal és future.get()-tel (a C++ szokásos módja).
#include <cstdio>
#include <future>
#include <vector>
long long kicsi(long long n) {
    long long s = 0;
    for (long long i = 0; i < n; i++) s += i % 5;
    return s;
}
int main() {
    long long osszeg = 0;
    for (int kor = 0; kor < 15; kor++) {
        std::vector<std::future<long long>> ts;
        for (int i = 0; i < 1000; i++) ts.push_back(std::async(std::launch::async, kicsi, 2000));
        for (auto &t : ts) osszeg += t.get();
    }
    std::printf("%lld\n", osszeg);
}
