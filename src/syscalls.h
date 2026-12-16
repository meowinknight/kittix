#pragma once
// kittix system call numbers: `int 0x80` with the number in eax, arguments in ebx, ecx, edx and the
// result in eax. shared by the kernel (src/prog.c) and programs (programs/kittix.h).
enum {
    SYS_EXIT = 0,        // (code)
    SYS_WRITE = 1,       // (text, length) -> length          print to the terminal
    SYS_GETKEY = 2,      // () -> key                          waits for a key
    SYS_POLLKEY = 3,     // () -> key, -1 = none               doesn't wait
    SYS_SLEEP = 4,       // (milliseconds)
    SYS_TICKS = 5,       // () -> milliseconds since boot
    SYS_READFILE = 6,    // (path, buffer, max) -> bytes read, -1 = no such file
    SYS_WRITEFILE = 7,   // (path, data, length) -> 0, -1 = can't
    SYS_CLEAR = 8,       // ()                                 clear the terminal
    SYS_RANDOM = 9,      // () -> a random number 0..2^31-1
    SYS_WINDOW = 10,     // (width, height, title) -> 0, -1 = not in the desktop    open the program's window
    SYS_PRESENT = 11,    // (pixels)    show width*height 0xRRGGBB pixels (row by row) in it
    SYS_MOUSE = 12,      // (&x, &y) -> buttons (1 left, 2 right), -1 = pointer not over the window
    // only for the window manager (a program started with `wm <name>`, src/wmhost.c); -1 for everyone else.
    // the other programs it starts are its "windows", named by the number SYS_WM_RUN returns
    SYS_WM_SCREEN = 13,  // (&width, &height)
    SYS_WM_SHOW = 14,    // (pixels, x | y << 16, w | h << 16)     that part of a whole-screen picture, to the screen
    SYS_WM_EVENT = 15,   // (struct wm_event*, ms) -> 1 = got one, 0 = none came in that time
    SYS_WM_RUN = 16,     // ("name args") -> its number, -1 = can't
    SYS_WM_DRAW = 17,    // (struct wm_draw*)                      a program's own picture, into the manager's
    SYS_WM_SENDKEY = 18, // (number, key)
    SYS_WM_POINT = 19,   // (number, x | y << 16, buttons)         the pointer, in its picture; buttons -1 = elsewhere
    SYS_WM_KILL = 20,    // (number)                               WM_END follows
};
enum { WM_KEY = 1,       // a = key
       WM_MOUSE,         // a, b = x, y on the screen; c = buttons (1 left, 2 right, 4 middle); d = wheel, + = down
       WM_OPEN,          // win opened its window: a, b = width, height of its picture; text = title
       WM_PAINT,         // win has a new picture: SYS_WM_DRAW gets it
       WM_TEXT,          // win printed text (0-terminated)
       WM_CLEAR,         // win wants its text cleared
       WM_END };         // win ended, its number is free again; text = what went wrong ("" = nothing)
struct wm_event { int type, win, a, b, c, d; char text[128]; };
// draws win's picture with its corner at x, y into px (w * h pixels), only inside left..right, top..bottom
struct wm_draw { int win; unsigned* px; int w, h, x, y, left, top, right, bottom; };
// keys from SYS_GETKEY / SYS_POLLKEY: letters and symbols as ascii, '\n' enter, '\b' backspace,
// 27 escape, '\t' tab; arrows and the like as below (the same numbers as the kernel's input.h)
#define KEY_LEFT  1000
#define KEY_RIGHT 1001
#define KEY_UP    1002
#define KEY_DOWN  1003
