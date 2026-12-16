// clock.c - the pc's battery clock (cmos), and the 64-bit division the compiler would want a library for
#include "kernel.h"

static int cmos(uint8_t reg) { outb(0x70, reg); return inb(0x71); }
static int bcd(int v) { return (v & 15) + (v >> 4) * 10; }
static void ready(void) { for (int spin = 0; (cmos(0x0A) & 0x80) && spin < 20000; spin++) { } }   // not while it counts on

void clock_read(int* hour, int* min, int* day, int* month, int* year) {
    ready();
    int sb = cmos(0x0B), h = cmos(0x04), m = cmos(0x02), d = cmos(0x07), mo = cmos(0x08), y = cmos(0x09), pm = h & 0x80;
    h &= 0x7F;
    if (!(sb & 4)) { h = bcd(h); m = bcd(m); d = bcd(d); mo = bcd(mo); y = bcd(y); }
    if (!(sb & 2)) { h %= 12; if (pm) h += 12; }      // 12-hour mode
    if (mo < 1 || mo > 12) mo = 1;
    *hour = h; *min = m; *day = d; *month = mo; *year = 2000 + y;
}

// milliseconds since 1970: the cmos clock once, then the timer
long long now_ms(void) {
    static long long base; static uint32_t base_ticks;
    if (!base) {
        ready();
        int bin = cmos(0x0B) & 4;
        int v[6] = { cmos(0x09), cmos(0x08), cmos(0x07), cmos(0x04) & 0x7F, cmos(0x02), cmos(0x00) };
        if (!bin) for (int i = 0; i < 6; i++) v[i] = bcd(v[i]);
        int y = 2000 + v[0], m = v[1] < 1 || v[1] > 12 ? 1 : v[1];   // ints: no 64-bit division in the kernel
        y -= m <= 2;                                  // days from civil (h. hinnant), 1970-01-01 = 0
        int era = y / 400, yoe = y - era * 400, doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + v[2] - 1;
        int days = era * 146097 + yoe * 365 + yoe / 4 - yoe / 100 + doy - 719468;
        base = (((long long)days * 24 + v[3]) * 60 + v[4]) * 60000 + v[5] * 1000LL;
        base_ticks = pit_ticks;
    }
    return base + (long long)(pit_ticks - base_ticks) * (1000 / PIT_HZ);
}

unsigned long long udiv64(unsigned long long n, unsigned long long d, unsigned long long* r) {
    if (!(n >> 32) && !(d >> 32)) { uint32_t a = (uint32_t)n, b = (uint32_t)d; if (r) *r = a % b; return a / b; }
    unsigned long long q = 0, rem = 0;
    int i = 63;
    while (i > 0 && !((n >> i) & 1)) i--;
    for (; i >= 0; i--) {
        rem = rem << 1 | ((n >> i) & 1);
        if (rem >= d) { rem -= d; q |= 1ULL << i; }
    }
    if (r) *r = rem;
    return q;
}
