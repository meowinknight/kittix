// primes: the sieve of eratosthenes, and fibonacci by recursion.   cc primes.c   then   ./primes 100
#include "kittix.h"

#define MAX 100000
char composite[MAX];

int fib(int n) {
    if (n < 2) return n;
    return fib(n - 1) + fib(n - 2);
}

int main(int argc, char** argv) {
    int limit = 200;
    int i, j, count = 0;
    if (argc > 1) limit = atoi(argv[1]);
    if (limit >= MAX) limit = MAX - 1;
    for (i = 2; i * i <= limit; i++)
        if (!composite[i])
            for (j = i * i; j <= limit; j += i) composite[j] = 1;
    print("primes up to "); print_int(limit); print(":\n");
    for (i = 2; i <= limit; i++)
        if (!composite[i]) {
            count++;
            if (count <= 50) { print_int(i); print(" "); }
        }
    if (count > 50) print("...");
    print("\n"); print_int(count); print(" primes.\n");
    int t = ticks_ms();
    print("fib(25) = "); print_int(fib(25));
    print(" ("); print_int(ticks_ms() - t); print(" ms)\n");
    return 0;
}
