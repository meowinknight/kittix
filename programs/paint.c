// paint: draw with the mouse. left button paints, right button erases.
// keys 1-8 pick a colour, + and - change the brush, c clears, escape quits.
#include "kittix.h"

#define W 480
#define H 320
static unsigned px[W * H];
static const unsigned colors[8] = { 0x000000, 0xE02020, 0x20A040, 0x2050E0, 0xF0C020, 0xA030C0, 0x20B0C0, 0xFFFFFF };

int main(int argc, char** argv) {
    (void)argc; (void)argv;
    if (open_window(W, H, "paint") < 0) { print("paint needs the desktop: run it from a terminal window in wm.\n"); return 1; }
    print("paint: left paints, right erases, 1-8 colour, +/- brush, c clear, esc quit\n");
    fill_rect(px, W, H, 0, 0, W, H, 0xFFFFFF);
    unsigned color = colors[0];
    int brush = 4, lx = -1, ly = -1;
    for (;;) {
        int k;
        while ((k = pollkey()) >= 0) {
            if (k == 27) return 0;
            if (k >= '1' && k <= '8') color = colors[k - '1'];
            if (k == '+' && brush < 40) brush += 2;
            if (k == '-' && brush > 2) brush -= 2;
            if (k == 'c') fill_rect(px, W, H, 0, 0, W, H, 0xFFFFFF);
        }
        int x, y, b = mouse(&x, &y);
        if (b > 0) {
            unsigned c = (b & 1) ? color : 0xFFFFFF;
            if (lx < 0) { lx = x; ly = y; }
            // fill in the gap since the last reading, so fast strokes stay unbroken
            int steps = (x - lx) * (x - lx) > (y - ly) * (y - ly) ? x - lx : y - ly;
            if (steps < 0) steps = -steps;
            for (int i = 0; i <= steps; i++) {
                int ix = steps ? lx + (x - lx) * i / steps : x, iy = steps ? ly + (y - ly) * i / steps : y;
                fill_rect(px, W, H, ix - brush / 2, iy - brush / 2, brush, brush, c);
            }
            lx = x; ly = y;
        } else lx = -1;
        present(px);
        sleep_ms(10);
    }
}
