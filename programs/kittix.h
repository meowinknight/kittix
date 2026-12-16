// everything a kittix program needs: system calls (src/syscalls.h) and a few small helpers.
// a program is one .c file in programs/ with a main(); build.py compiles it into /bin/<name>.
#pragma once
#include "syscalls.h"

static inline int sys3(int n, int a, int b, int c) {
    int r;
    __asm__ volatile("int $0x80" : "=a"(r) : "a"(n), "b"(a), "c"(b), "d"(c) : "memory");
    return r;
}
static inline void exit(int code) { sys3(SYS_EXIT, code, 0, 0); for (;;) { } }
static inline int  write(const char* s, int n) { return sys3(SYS_WRITE, (int)s, n, 0); }
static inline int  getkey(void) { return sys3(SYS_GETKEY, 0, 0, 0); }
static inline int  pollkey(void) { return sys3(SYS_POLLKEY, 0, 0, 0); }
static inline void sleep_ms(int ms) { sys3(SYS_SLEEP, ms, 0, 0); }
static inline int  ticks_ms(void) { return sys3(SYS_TICKS, 0, 0, 0); }
static inline int  readfile(const char* path, char* buf, int max) { return sys3(SYS_READFILE, (int)path, (int)buf, max); }
static inline int  writefile(const char* path, const char* data, int n) { return sys3(SYS_WRITEFILE, (int)path, (int)data, n); }
static inline void clear(void) { sys3(SYS_CLEAR, 0, 0, 0); }
static inline int  listdir(const char* path, char* names, int max) { return sys3(SYS_LISTDIR, (int)path, (int)names, max); }
static inline int  makedir(const char* path) { return sys3(SYS_MAKEDIR, (int)path, 0, 0); }
static inline int  removefile(const char* path) { return sys3(SYS_REMOVE, (int)path, 0, 0); }
static inline unsigned unixtime(void) { return (unsigned)sys3(SYS_TIME, 0, 0, 0); }
static inline int  getcwd(char* path, int max) { return sys3(SYS_GETCWD, (int)path, max, 0); }
static inline int  fetch(const char* url, const char* post, char* buf, int max, char* err) { struct fetch f = { url, post, buf, max, err }; return sys3(SYS_FETCH, (int)&f, 0, 0); }
static inline int  random(void) { return sys3(SYS_RANDOM, 0, 0, 0); }

static inline int  strlen(const char* s) { int n = 0; while (s[n]) n++; return n; }
static inline int  strcmp(const char* a, const char* b) { while (*a && *a == *b) { a++; b++; } return (unsigned char)*a - (unsigned char)*b; }
static inline void print(const char* s) { write(s, strlen(s)); }
static inline void print_int(int v) {
    char t[12]; int n = 0, neg = v < 0;
    unsigned u = neg ? 0u - (unsigned)v : (unsigned)v;
    do { t[n++] = (char)('0' + u % 10); u /= 10; } while (u);
    if (neg) t[n++] = '-';
    while (n) write(&t[--n], 1);
}
static inline int atoi(const char* s) {
    int v = 0, neg = *s == '-';
    if (neg) s++;
    while (*s >= '0' && *s <= '9') v = v * 10 + *s++ - '0';
    return neg ? -v : v;
}
// reads a line of typing (shown as it's typed, backspace works) into buf; returns its length
static inline int readline(char* buf, int max) {
    int n = 0;
    for (;;) {
        int k = getkey();
        if (k == '\n') { write("\n", 1); break; }
        if (k == '\b') { if (n) { n--; write("\b", 1); } continue; }
        if (k >= 32 && k < 127 && n < max - 1) { buf[n++] = (char)k; write(&buf[n - 1], 1); }
    }
    buf[n] = 0;
    return n;
}

// ---- graphics (only in the desktop: run the program from a terminal window there)
// draw into your own pixel array (0xRRGGBB, row by row), then present() it to show it.
// open_window(w, h, "title") once first; it fails (returns -1) in the text shell.
static inline int  open_window(int w, int h, const char* title) { return sys3(SYS_WINDOW, w, h, (int)title); }
static inline void present(const unsigned* pixels) { sys3(SYS_PRESENT, (int)pixels, 0, 0); }
// the pointer over your window: buttons (1 left, 2 right) and position in your pixels; -1 = elsewhere
static inline int  mouse(int* x, int* y) { return sys3(SYS_MOUSE, (int)x, (int)y, 0); }
#define RGB(r, g, b) ((unsigned)(r) << 16 | (unsigned)(g) << 8 | (unsigned)(b))
// a filled rectangle, cut to the w x h picture
static inline void fill_rect(unsigned* px, int w, int h, int x, int y, int rw, int rh, unsigned color) {
    if (x < 0) { rw += x; x = 0; }
    if (y < 0) { rh += y; y = 0; }
    if (x + rw > w) rw = w - x;
    if (y + rh > h) rh = h - y;
    for (int r = 0; r < rh; r++) for (int c = 0; c < rw; c++) px[(y + r) * w + x + c] = color;
}

int main(int argc, char** argv);
// the kernel starts here with the command's words; main's return value is the exit code
void _start(int argc, char** argv) { exit(main(argc, argv)); }
