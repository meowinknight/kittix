// the mandelbrot set, in a window. click to zoom in where you click, right-click to zoom out,
// escape to quit. all integer maths: 1.0 is 4096 here.     cc mandel.c   then   ./mandel
#include "kittix.h"

#define W 320
#define H 240
#define ONE 4096
int px[W * H];
int palette[64];

void draw(int cx, int cy, int scale) {
    int x, y, i;
    for (y = 0; y < H; y++) {
        int ci = cy + (y - H / 2) * scale;
        for (x = 0; x < W; x++) {
            int cr = cx + (x - W / 2) * scale;
            int zr = 0, zi = 0;
            for (i = 0; i < 63; i++) {
                int rr = zr * zr / ONE, ii = zi * zi / ONE;
                if (rr + ii > 4 * ONE) break;
                zi = 2 * zr * zi / ONE + ci;
                zr = rr - ii + cr;
            }
            px[y * W + x] = palette[i];
        }
        if (y % 16 == 15) present(px);            // show it as it's drawn
    }
    present(px);
}

int main() {
    int i, cx = -ONE / 2, cy = 0, scale = 3 * ONE / W, mx, my, last = 0;
    if (open_window(W, H, "mandelbrot") < 0) { print("run me from a terminal in the desktop (wm)\n"); return 1; }
    for (i = 0; i < 63; i++) palette[i] = RGB(i * 4, i * i % 256, 255 - i * 4);
    palette[63] = 0;
    print("click: zoom in, right-click: zoom out, escape: quit\n");
    draw(cx, cy, scale);
    for (;;) {
        if (pollkey() == 27) return 0;
        int b = mouse(&mx, &my);
        if (b > 0 && !last) {
            cx += (mx - W / 2) * scale;
            cy += (my - H / 2) * scale;
            if (b & 1) { if (scale > 1) scale = scale / 2; } else scale = scale * 2;
            draw(cx, cy, scale);
        }
        last = b > 0 ? b : 0;
        sleep_ms(20);
    }
}
