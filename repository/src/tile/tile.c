// tile: a small tiling window manager. start it from the text shell with `wm tile`.
// windows never overlap: the first gets the left half, the others share the right half.
// f2 (or just typing, with no window open) starts a program, f1 / alt+tab / a click picks a window,
// f3 makes it the big one, f4 closes it, f10 leaves.
#include "kittix_wm.h"
#include "font8x16.c"

enum { wins = 16, cols = 160, rows = 70, bar = 22, edge = 2, head = 18 };
static unsigned px[1920 * 1080];
static int sw, sh;
static struct win { int id, pw, ph, done, x, y, w, h, n, c; char title[40]; char t[rows][cols]; } w[wins];   // n, c: text line and column
static int order[wins], nw, focus, asking = 1, btn_was;   // order: places on the screen, slots of w[]
static char cmd[100], msg[60] = "type a program's name and press enter, e.g. paint";
static int cn;

static void text(int x, int y, int right, const char* s, unsigned c) {
    for (; *s && x + 8 <= right; s++, x += 8) {
        if (*s <= 32 || *s > 126) continue;
        for (int r = 0; r < 16; r++) for (int b = 0; b < 8; b++)
            if (font8x16[*s - 32][r] & (128 >> b)) px[(y + r) * sw + x + b] = c;
    }
}
static void copy(char* to, const char* s, int max) { int i = 0; while (s[i] && i < max - 1) { to[i] = s[i]; i++; } to[i] = 0; }
static struct win* find(int id) { for (int i = 0; i < nw; i++) if (!w[order[i]].done && w[order[i]].id == id) return &w[order[i]]; return 0; }

static void draw_bar(void) {
    char line[120]; int n = 0;
    fill_rect(px, sw, sh, 0, 0, sw, bar, 0x1E2B3A);
    if (asking) { copy(line, "run: ", 10); n = 5; for (int i = 0; i < cn; i++) line[n++] = cmd[i]; line[n++] = '_'; line[n] = 0; text(8, 3, sw, line, 0xFFFFFF); }
    else text(8, 3, sw, "f2 run  f1 next  f3 big  f4 close  f10 leave", 0x9DB2C8);
    if (msg[0]) text(sw - 8 - 8 * strlen(msg), 3, sw, msg, 0xFFD166);
    wm_show(px, 0, 0, sw, bar);
}
static void draw_win(int i) {
    struct win* v = &w[order[i]];
    unsigned c = i == focus ? 0x3D8BFD : 0x39424E;
    fill_rect(px, sw, sh, v->x, v->y, v->w, v->h, c);
    text(v->x + 6, v->y + 1, v->x + v->w - 6, v->title, 0xFFFFFF);
    int x = v->x + edge, y = v->y + head, iw = v->w - 2 * edge, ih = v->h - head - edge;
    fill_rect(px, sw, sh, x, y, iw, ih, 0x10151B);
    if (v->pw) {                                      // its picture, in the middle
        struct wm_draw d = { v->id, px, sw, sh, x + (iw - v->pw) / 2, y + (ih - v->ph) / 2, x, y, x + iw, y + ih };
        wm_draw(&d);
    } else {
        int fit = ih / 16, from = v->n >= fit ? v->n - fit + 1 : 0;
        for (int r = from; r <= v->n; r++) text(x + 4, y + (r - from) * 16, x + iw, v->t[r], 0xD6DEE6);
    }
    wm_show(px, v->x, v->y, v->w, v->h);
}
static void layout(void) {
    int top = bar, h = sh - bar;
    if (focus >= nw) focus = nw - 1;
    if (focus < 0) focus = 0;
    if (!nw) asking = 1;
    fill_rect(px, sw, sh, 0, 0, sw, sh, 0x18202A);
    for (int i = 0; i < nw; i++) {
        struct win* v = &w[order[i]];
        v->x = i ? sw / 2 : 0; v->w = nw == 1 ? sw : sw / 2;
        v->y = i ? top + (i - 1) * h / (nw - 1) : top;
        v->h = i ? top + i * h / (nw - 1) - v->y : h;
        draw_win(i);
    }
    if (!nw) wm_show(px, 0, 0, sw, sh);
    draw_bar();
}
static void put(struct win* v, const char* s) {       // text a program printed
    int fit = (v->w - 2 * edge - 8) / 8;
    if (fit > cols - 1) fit = cols - 1;
    for (; *s; s++) {
        if (*s == '\b') { if (v->c) v->t[v->n][--v->c] = 0; continue; }
        if (*s != '\n') { v->t[v->n][v->c++] = *s; v->t[v->n][v->c] = 0; }
        if (*s != '\n' && v->c < fit) continue;
        v->c = 0;
        if (v->n < rows - 1) v->n++;
        else for (int r = 1; r < rows; r++) copy(v->t[r - 1], v->t[r], cols);
        v->t[v->n][0] = 0;
    }
}
static void run(void) {
    int s = 0;
    cmd[cn] = 0;
    msg[0] = 0;
    asking = 0;
    for (; s < wins; s++) { int used = 0; for (int i = 0; i < nw; i++) used |= order[i] == s; if (!used) break; }
    int id = cn && s < wins ? wm_run(cmd) : -1;
    if (id < 0) { if (cn) copy(msg, s < wins ? "no such program, or too many running" : "too many windows", sizeof msg); }
    else {
        struct win* v = &w[s];
        v->id = id; v->pw = v->ph = v->done = v->n = v->c = 0; v->t[0][0] = 0;
        copy(v->title, cmd, sizeof v->title);
        order[nw] = s;
        focus = nw++;
    }
    cn = 0;
    layout();
}
static void drop(int i) {
    nw--;
    for (; i < nw; i++) order[i] = order[i + 1];
    layout();
}
static void key(int k) {
    if (k == KEY_F(2)) { asking = 1; cn = 0; draw_bar(); }
    else if (asking && k == '\n') run();
    else if (asking && k == 27) { cn = 0; asking = !nw; draw_bar(); }
    else if (asking && k == '\b') { if (cn) cn--; draw_bar(); }
    else if (asking && k >= 32 && k < 127) { if (cn < (int)sizeof cmd - 1) cmd[cn++] = (char)k; draw_bar(); }
    else if (!nw || asking || k == KEY_ALT_UP) return;
    else if (k == KEY_F(1) || k == KEY_ALT_TAB) { int was = focus; focus = (focus + 1) % nw; draw_win(was); draw_win(focus); }
    else if (k == KEY_F(3)) { int o = order[0]; order[0] = order[focus]; order[focus] = o; focus = 0; layout(); }
    else if (k == KEY_F(4)) { if (w[order[focus]].done) drop(focus); else wm_kill(w[order[focus]].id); }
    else if (!w[order[focus]].done) wm_key(w[order[focus]].id, k);
}
static void mouse_at(int x, int y, int b) {
    for (int i = 0; i < nw; i++) {
        struct win* v = &w[order[i]];
        int in = x >= v->x && x < v->x + v->w && y >= v->y && y < v->y + v->h;
        if (in && b && !btn_was && i != focus) { int was = focus; focus = i; draw_win(was); draw_win(i); }
        if (v->done || !v->pw) continue;
        int cx = x - v->x - edge - (v->w - 2 * edge - v->pw) / 2, cy = y - v->y - head - (v->h - head - edge - v->ph) / 2;
        in = in && cx >= 0 && cy >= 0 && cx < v->pw && cy < v->ph;
        wm_point(v->id, in ? cx : 0, in ? cy : 0, in ? b : -1);
    }
    btn_was = b;
}

int main(int argc, char** argv) {
    (void)argc; (void)argv;
    if (wm_screen(&sw, &sh) < 0) { print("tile is a window manager: leave the desktop (f10), then type: wm tile\n"); return 1; }
    layout();
    for (;;) {
        static struct wm_event e;
        if (wm_event(&e, 1000) != 1) continue;
        struct win* v = find(e.win);
        if (e.type == WM_KEY) key(e.a);
        else if (e.type == WM_MOUSE) mouse_at(e.a, e.b, e.c);
        else if (!v) continue;
        else if (e.type == WM_OPEN) { v->pw = e.a; v->ph = e.b; copy(v->title, e.text, sizeof v->title); }
        else if (e.type == WM_TEXT) put(v, e.text);
        else if (e.type == WM_CLEAR) { v->n = v->c = 0; v->t[0][0] = 0; }
        else if (e.type == WM_END) {
            int i = 0; while (&w[order[i]] != v) i++;
            if (v->pw && !e.text[0]) { drop(i); continue; }   // a picture goes with its program; text stays to be read
            v->done = 1; v->pw = 0;
            put(v, e.text[0] ? e.text : "(ended, f4 closes)");
        }
        if (v) for (int i = 0; i < nw; i++) if (&w[order[i]] == v) draw_win(i);
    }
}
