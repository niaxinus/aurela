// Szótár: std::unordered_map egész és std::string kulccsal.
#include <cstdio>
#include <string>
#include <unordered_map>
int main() {
    std::unordered_map<long long, long long> m;
    for (long long i = 0; i < 1500000; i++) m[i * 7 % 1000003] = i;
    long long osszeg = 0;
    for (long long i = 0; i < 1500000; i++) {
        auto it = m.find(i);
        osszeg += it == m.end() ? 0 : it->second;
    }
    for (long long i = 0; i < 500000; i++) m.erase(i * 7 % 1000003);
    std::printf("%lld\n%zu\n", osszeg, m.size());
    std::unordered_map<std::string, long long> nevek;
    for (long long i = 0; i < 300000; i++) {
        std::string k = "kulcs" + std::to_string(i % 50000);
        nevek[k] = nevek[k] + 1;
    }
    std::printf("%zu\n", nevek.size());
}
