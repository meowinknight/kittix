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
};
// keys from SYS_GETKEY / SYS_POLLKEY: letters and symbols as ascii, '\n' enter, '\b' backspace,
// 27 escape, '\t' tab; arrows and the like as below (the same numbers as the kernel's input.h)
#define KEY_LEFT  1000
#define KEY_RIGHT 1001
#define KEY_UP    1002
#define KEY_DOWN  1003
