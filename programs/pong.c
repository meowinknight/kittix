// pong against the computer: up / down (or w / s) move your paddle on the left. first to 7 wins.
// the score is the row of dots at the top. escape quits.
#include "kittix.h"

#define W 400
#define H 300
static unsigned px[W * H];

int main(int argc, char** argv) {
    (void)argc; (void)argv;
    if (open_window(W, H, "pong") < 0) { print("pong needs the desktop: run it from a terminal window in wm.\n"); return 1; }
    int py = H / 2 - 25, cy = H / 2 - 25, me = 0, cpu = 0;
    int bx = W / 2 * 16, by = H / 2 * 16, dx = 48, dy = 24;   // ball in 1/16 pixels
    int up = 0, down = 0, last = ticks_ms();
    while (me < 7 && cpu < 7) {
        int k;
        while ((k = pollkey()) >= 0) {
            if (k == 27) return 0;
            if (k == KEY_UP || k == 'w') { up = 6; down = 0; }
            if (k == KEY_DOWN || k == 's') { down = 6; up = 0; }
        }
        if (up) { py -= 7; up--; }                    // a key press moves for a few frames (no key-up events)
        if (down) { py += 7; down--; }
        int ty = by / 16 - 25;                         // the computer follows the ball, a bit slowly
        cy += ty > cy + 3 ? 3 : ty < cy - 3 ? -3 : 0;
        if (py < 0) py = 0;
        if (py > H - 50) py = H - 50;
        if (cy < 0) cy = 0;
        if (cy > H - 50) cy = H - 50;
        bx += dx; by += dy;
        int x = bx / 16, y = by / 16;
        if (y < 0 || y > H - 8) { dy = -dy; by += 2 * dy; }
        if (dx < 0 && x <= 18 && x >= 8 && y + 8 > py && y < py + 50) { dx = -dx + 2; dy += (y - py - 21) * 2; }
        if (dx > 0 && x >= W - 26 && x <= W - 16 && y + 8 > cy && y < cy + 50) { dx = -dx - 2; dy += (y - cy - 21) * 2; }
        if (x < 0 || x > W) {
            if (x < 0) cpu++; else me++;
            bx = W / 2 * 16; by = H / 2 * 16;
            dx = x < 0 ? 48 : -48; dy = random() % 48 - 24;
        }
        fill_rect(px, W, H, 0, 0, W, H, RGB(10, 20, 40));
        for (int i = 0; i < H; i += 20) fill_rect(px, W, H, W / 2 - 1, i, 2, 10, RGB(80, 90, 110));
        fill_rect(px, W, H, 10, py, 8, 50, RGB(240, 240, 240));
        fill_rect(px, W, H, W - 18, cy, 8, 50, RGB(240, 240, 240));
        fill_rect(px, W, H, bx / 16, by / 16, 8, 8, RGB(250, 210, 60));
        for (int i = 0; i < me; i++) fill_rect(px, W, H, W / 2 - 20 - i * 12, 8, 8, 8, RGB(80, 200, 120));
        for (int i = 0; i < cpu; i++) fill_rect(px, W, H, W / 2 + 12 + i * 12, 8, 8, 8, RGB(220, 80, 80));
        present(px);
        int wait = 16 - (ticks_ms() - last);           // about 60 frames a second
        if (wait > 0) sleep_ms(wait);
        last = ticks_ms();
    }
    print(me == 7 ? "you win!\n" : "the computer wins.\n");
    return 0;
}
