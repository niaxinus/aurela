// Eratoszthenész szitája (std::vector<bool>, push_back-kel feltöltve, mint az Aurelában).
#include <cstdio>
#include <vector>
int main() {
    long long n = 6000000;
    std::vector<bool> szita;
    for (long long i = 0; i < n; i++) szita.push_back(true);
    long long db = 0;
    for (long long i = 2; i < n; i++)
        if (szita[i]) {
            db++;
            for (long long j = i * i; j < n; j += i) szita[j] = false;
        }
    std::printf("%lld\n", db);
}
