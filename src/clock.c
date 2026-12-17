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

static long long base; static uint32_t base_ticks;    // of now_ms
static void cmos_set(uint8_t reg, int v) { outb(0x70, reg); outb(0x71, (uint8_t)v); }

// "2026-12-17 14:30" -> the battery clock. 0 = not a date (it knows 2000 to 2099)
int clock_set(const char* t) {
    static const char form[] = "dddd-dd-dd dd:dd";
    static const uint8_t len[12] = { 31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31 };
    int v[5] = { 0 }, f = 0;                          // year, month, day, hour, minute
    for (int i = 0; i < (int)sizeof form; i++) {      // the 0 at the end counts too
        if (form[i] != 'd') { if (t[i] != form[i]) return 0; f++; }
        else if (t[i] < '0' || t[i] > '9') return 0;
        else v[f] = v[f] * 10 + (t[i] - '0');
    }
    if (v[0] < 2000 || v[0] > 2099 || v[1] < 1 || v[1] > 12 || v[2] < 1 || v[3] > 23 || v[4] > 59) return 0;
    if (v[2] > len[v[1] - 1] + (v[1] == 2 && v[0] % 4 == 0)) return 0;
    int sb = cmos(0x0B), pm = 0;
    if (!(sb & 2)) { pm = v[3] >= 12 ? 0x80 : 0; v[3] = v[3] % 12 ? v[3] % 12 : 12; }   // 12-hour mode
    int out[6] = { v[0] - 2000, v[1], v[2], v[3], v[4], 0 };
    static const uint8_t reg[6] = { 0x09, 0x08, 0x07, 0x04, 0x02, 0x00 };
    cmos_set(0x0B, sb | 0x80);                        // it stands still meanwhile
    for (int i = 0; i < 6; i++) {
        int b = sb & 4 ? out[i] : out[i] / 10 << 4 | out[i] % 10;
        cmos_set(reg[i], i == 3 ? b | pm : b);
    }
    cmos_set(0x0B, sb & ~0x80);
    base = 0;                                         // now_ms reads it again
    return 1;
}

// milliseconds since 1970: the cmos clock once, then the timer
long long now_ms(void) {
    if (!base) {
        int h, mi, d, m, y;
        clock_read(&h, &mi, &d, &m, &y);
        int sec = cmos(0x00);
        if (!(cmos(0x0B) & 4)) sec = bcd(sec);
        y -= m <= 2;                                  // days from civil (h. hinnant), 1970-01-01 = 0
        int era = y / 400, yoe = y - era * 400, doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
        int days = era * 146097 + yoe * 365 + yoe / 4 - yoe / 100 + doy - 719468;
        base = (((long long)days * 24 + h) * 60 + mi) * 60000 + sec * 1000LL;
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
