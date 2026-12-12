// Mandelbrot, egy szálon (idiomatikus C++: std::transform + std::accumulate).
#include <algorithm>
#include <cstdio>
#include <numeric>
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
    std::transform(xs.begin(), xs.end(), l.begin(), pont);
    std::printf("%lld\n", std::accumulate(l.begin(), l.end(), 0LL));
}
