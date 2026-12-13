// gfxtest: finds which part of running a graphical program resets a pc. run the steps in order
// (from a terminal in the desktop); the first one that crashes points at the culprit.
//   gfxtest 1   no window: computes nonstop for 10 s      -> the timer interrupting a busy program
//   gfxtest 2   opens a window, never draws, waits 10 s   -> window creation (SYS_WINDOW)
//   gfxtest 3   window + one picture, waits 10 s          -> showing a picture once (SYS_PRESENT)
//   gfxtest 4   window, new picture every frame, 10 s     -> the full drawing loop, like pong
#include "kittix.h"

static unsigned px[64 * 64];

int main(int argc, char** argv) {
    int step = argc > 1 ? atoi(argv[1]) : 0;
    if (step < 1 || step > 4) { print("usage: gfxtest 1|2|3|4 (try them in order, in the desktop)\n"); return 1; }
    print("gfxtest step "); print_int(step); print(": running for 10 seconds...\n");
    int end = ticks_ms() + 10000;
    if (step == 1) {
        volatile unsigned x = 0;
        while (ticks_ms() < end)
            for (int i = 0; i < 1000000; i++) x += i;   // no waiting: only the timer stops it
    } else {
        if (open_window(64, 64, "gfxtest") < 0) { print("needs the desktop: run it from a terminal in wm\n"); return 1; }
        if (step == 2) while (ticks_ms() < end) sleep_ms(100);
        else {
            int frame = 0;
            do {
                for (int i = 0; i < 64 * 64; i++) px[i] = RGB((i + frame) & 255, frame & 255, 128);
                present(px);
                frame++;
                if (step == 3) while (ticks_ms() < end) sleep_ms(100);
            } while (ticks_ms() < end);
        }
    }
    print("step "); print_int(step); print(" passed.\n");
    return 0;
}
