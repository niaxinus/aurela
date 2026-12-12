// Prímek, minden magon: std::thread, munkadarabok atomikus számlálóról, jelzők, majd sorrendben gyűjtés.
#include <atomic>
#include <cstdio>
#include <thread>
#include <vector>
static bool prim(long long n) {
    if (n < 2) return false;
    for (long long d = 2; d * d <= n; d++) if (n % d == 0) return false;
    return true;
}
int main() {
    std::vector<long long> xs;
    for (long long i = 0; i < 3000000; i++) xs.push_back(i);
    std::vector<char> jel(xs.size());
    std::atomic<size_t> kov{0};
    const size_t darab = 4096;
    unsigned db = std::thread::hardware_concurrency();
    std::vector<std::thread> sz;
    for (unsigned t = 0; t < db; t++)
        sz.emplace_back([&] {
            for (size_t a; (a = kov.fetch_add(darab)) < xs.size();)
                for (size_t i = a; i < std::min(a + darab, xs.size()); i++) jel[i] = prim(xs[i]);
        });
    for (auto &t : sz) t.join();
    std::vector<long long> p;
    for (size_t i = 0; i < xs.size(); i++) if (jel[i]) p.push_back(xs[i]);
    std::printf("%zu\n", p.size());
}
