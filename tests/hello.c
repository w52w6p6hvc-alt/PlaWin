#include <windows.h>

static void print(const char *s) {
    DWORD n;
    WriteFile(GetStdHandle(STD_OUTPUT_HANDLE), s, lstrlenA(s), &n, 0);
}

static void number(int x) {
    char b[16];
    int i = 15;
    int neg = x < 0;
    unsigned u = neg ? -(unsigned)x : (unsigned)x;
    b[i] = 0;
    do { b[--i] = '0' + u % 10; u /= 10; } while (u);
    if (neg) b[--i] = '-';
    print(b + i);
    print(" ");
}

void start(void) {
    volatile int limit = 30, neg = -1000, seven = 7;
    int primes = 0, sum = 0;
    char sieve[200];
    print("Merhaba, PlaWin!\n");
    for (int i = 0; i < 200; i++) sieve[i] = 1;
    for (int i = 2; i < 200; i++) {
        if (!sieve[i]) continue;
        primes++;
        for (int j = i * i; j < 200; j += i) sieve[j] = 0;
    }
    for (int i = 1; i <= limit; i++) sum += i * i;
    number(primes);
    number(sum);
    number(neg / seven);
    number(neg % seven);
    number((int)((long long)neg * neg * seven / 1000));
    print("\n");
    ExitProcess(0);
}
