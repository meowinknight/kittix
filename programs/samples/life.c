// conway's game of life in a window: click to add cells, space for a new random world, escape quits.
//     cc life.c   then   ./life
#include "kittix.h"

#define CW 128
#define CH 96
#define SZ 3
int px[CW * SZ * CH * SZ];
char cells[CW * CH], next_cells[CW * CH];

void seed() {
    int i;
    for (i = 0; i < CW * CH; i++) cells[i] = random() % 4 == 0;
}

void step() {
    int x, y, dx, dy;
    for (y = 0; y < CH; y++)
        for (x = 0; x < CW; x++) {
            int n = 0;
            for (dy = -1; dy <= 1; dy++)
                for (dx = -1; dx <= 1; dx++)
                    if (dx || dy) n += cells[(y + dy + CH) % CH * CW + (x + dx + CW) % CW];
            char alive = cells[y * CW + x];
            next_cells[y * CW + x] = n == 3 || (alive && n == 2);
        }
    for (x = 0; x < CW * CH; x++) cells[x] = next_cells[x];
}

void draw() {
    int x, y;
    for (y = 0; y < CH; y++)
        for (x = 0; x < CW; x++)
            fill_rect(px, CW * SZ, CH * SZ, x * SZ, y * SZ, SZ, SZ, cells[y * CW + x] ? RGB(120, 230, 140) : RGB(16, 24, 32));
    present(px);
}

int main() {
    int mx, my, gen = 0;
    if (open_window(CW * SZ, CH * SZ, "life") < 0) { print("run me from a terminal in the desktop (wm)\n"); return 1; }
    print("game of life: click to draw, space for a new world, escape to quit\n");
    seed();
    for (;;) {
        int k = pollkey();
        if (k == 27) break;
        if (k == ' ') seed();
        if (mouse(&mx, &my) & 1) {
            int cx = mx / SZ, cy = my / SZ;
            cells[cy * CW + cx] = 1; cells[cy * CW + (cx + 1) % CW] = 1; cells[((cy + 1) % CH) * CW + cx] = 1;
        }
        step();
        draw();
        gen++;
    }
    print_int(gen); print(" generations.\n");
    return 0;
}
