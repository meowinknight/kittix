// a stopwatch: counts up in tenths of a second until you press a key.
// it keeps running while you use other windows: programs run beside the desktop.
#include "kittix.h"

int main(int argc, char** argv) {
    (void)argc; (void)argv;
    print("stopwatch running - press any key to stop.\n");
    int start = ticks_ms(), shown = 0;
    for (;;) {
        int t = (ticks_ms() - start) / 100;           // tenths
        for (int i = 0; i < shown; i++) write("\b", 1);   // rub out the last reading
        char buf[16]; int n = 0, s = t / 10;
        char d[12]; int k = 0;
        do { d[k++] = (char)('0' + s % 10); s /= 10; } while (s);
        while (k) buf[n++] = d[--k];
        buf[n++] = '.'; buf[n++] = (char)('0' + t % 10); buf[n++] = ' '; buf[n++] = 's';
        write(buf, n);
        shown = n;
        if (pollkey() >= 0) break;
        sleep_ms(100);
    }
    print("\nstopped.\n");
    return 0;
}
