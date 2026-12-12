// Függvényhívás és egész aritmetika: rekurzív Fibonacci.
#include <cstdio>
long long fib(long long n) { return n < 2 ? n : fib(n - 1) + fib(n - 2); }
int main() { std::printf("%lld\n", fib(38)); }
