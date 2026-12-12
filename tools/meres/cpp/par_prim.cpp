// Prímek próbaosztással, egy szálon (idiomatikus C++: std::copy_if).
#include <algorithm>
#include <cstdio>
#include <vector>
static bool prim(long long n) {
    if (n < 2) return false;
    for (long long d = 2; d * d <= n; d++) if (n % d == 0) return false;
    return true;
}
int main() {
    std::vector<long long> xs;
    for (long long i = 0; i < 3000000; i++) xs.push_back(i);
    std::vector<long long> p;
    std::copy_if(xs.begin(), xs.end(), std::back_inserter(p), prim);
    std::printf("%zu\n", p.size());
}
