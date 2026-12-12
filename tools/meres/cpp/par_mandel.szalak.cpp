// Mandelbrot, minden magon: std::thread, munkadarabok atomikus számlálóról (OpenMP nélkül így szokás).
#include <atomic>
#include <cstdio>
#include <thread>
#include <vector>
static long long pont(long long i) {
    double x0 = double(i % 1200) / 400.0 - 2.0, y0 = double(i / 1200) / 400.0 - 1.0, x = 0, y = 0;
    long long n = 0;
    while (n < 200 && x * x + y * y <= 4.0) { double t = x * x - y * y + x0; y = 2.0 * x * y + y0; x = t; n++; }
    return n;
}
int main() {
    std::vector<long long> xs;
    for (long long i = 0; i < 960000; i++) xs.push_back(i);
    std::vector<long long> l(xs.size());
    std::atomic<size_t> kov{0};
    const size_t darab = 4096;
    unsigned db = std::thread::hardware_concurrency();
    std::vector<std::thread> sz;
    for (unsigned t = 0; t < db; t++)
        sz.emplace_back([&] {
            for (size_t a; (a = kov.fetch_add(darab)) < xs.size();)
                for (size_t i = a; i < std::min(a + darab, xs.size()); i++) l[i] = pont(xs[i]);
        });
    for (auto &t : sz) t.join();
    long long s = 0;
    for (auto v : l) s += v;
    std::printf("%lld\n", s);
}
