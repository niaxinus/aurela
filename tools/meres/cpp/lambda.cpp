// Függvényértékek: map, filter, reduce (std::transform / copy_if / accumulate lambdákkal).
#include <algorithm>
#include <cstdio>
#include <numeric>
#include <vector>
int main() {
    std::vector<long long> xs;
    for (long long i = 0; i < 200000; i++) xs.push_back(i);
    long long osszeg = 0;
    for (long long kor = 0; kor < 80; kor++) {
        long long szorzo = kor + 1;
        std::vector<long long> ys(xs.size());
        std::transform(xs.begin(), xs.end(), ys.begin(), [&](long long x) { return x * szorzo + 1; });
        std::vector<long long> zs;
        std::copy_if(ys.begin(), ys.end(), std::back_inserter(zs), [](long long x) { return x % 3 == 0; });
        osszeg += std::accumulate(zs.begin(), zs.end(), 0LL, [](long long a, long long x) { return a + x % 1000; });
    }
    std::printf("%lld\n", osszeg);
}
