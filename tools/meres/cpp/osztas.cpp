// Egész osztás és maradék szoros ciklusban.
#include <cstdio>
long long lnko(long long a, long long b) {
    while (b != 0) { long long t = a % b; a = b; b = t; }
    return a;
}
int main() {
    long long osszeg = 0;
    for (long long i = 1; i < 3000; i++)
        for (long long j = 1; j < 3000; j++) osszeg += lnko(i, j) + i / j;
    std::printf("%lld\n", osszeg);
}
