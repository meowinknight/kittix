// kittix test program: each mode does one thing a program must not be able to get away with,
// or checks one thing the kernel must handle. used by the 1.0 test plan (tests/README.md).
#include "kittix.h"

static int same(const char* a, const char* b) { return !strcmp(a, b); }

int main(int argc, char** argv) {
    const char* m = argc > 1 ? argv[1] : "";
    if (same(m, "crash")) { print("writing to address 0...\n"); *(volatile int*)0 = 1; }
    else if (same(m, "kread")) { print("reading kernel memory at 1 mb...\n"); print_int(*(volatile int*)0x00100000); }
    else if (same(m, "kwrite")) { print("writing kernel memory at 1 mb...\n"); *(volatile int*)0x00100000 = 0; }
    else if (same(m, "other")) { print("reading past my own memory (where another program could be)...\n"); print_int(*(volatile int*)0x05000000); }
    else if (same(m, "badptr")) {
        print("write() from a kernel address returns "); print_int(write((const char*)0x00100000, 64)); print("\n");
        print("readfile() into a kernel address returns "); print_int(readfile("/etc/pkg.conf", (char*)0x00100000, 64)); print("\n");
        print("write() running off the end of my memory returns "); print_int(write((const char*)0x04FFFFF0, 64)); print("\n");
        print("mouse() with kernel pointers returns "); print_int(sys3(SYS_MOUSE, 0x00100000, 0x00100000, 0)); print("\n");
    }
    else if (same(m, "badstr")) {                     // a path with no end inside my memory
        char* p = (char*)0x04FFFFFF; *p = 'A';
        print("readfile() with an unterminated path returns "); print_int(readfile(p, (char*)0x04000000, 4)); print("\n");
        print("writefile() with an unterminated path returns "); print_int(writefile(p, "x", 1)); print("\n");
    }
    else if (same(m, "badsys")) { print("system call 999 returns "); print_int(sys3(999, 1, 2, 3)); print("\n"); print("system call -1 returns "); print_int(sys3(-1, 0, 0, 0)); print("\n"); }
    else if (same(m, "badwin")) {
        open_window(400, 300, "badwin");
        print("present() with pixels past my memory... ");
        present((const unsigned*)0x04FFFF00);
        print("still running\n");
    }
    else if (same(m, "loop")) { print("looping forever without system calls...\n"); for (volatile int i = 0;; i++) { } }
    else if (same(m, "spin")) { for (int i = 1; i <= 10; i++) { print(argc > 2 ? argv[2] : "spin"); print(" "); print_int(i); print("\n"); sleep_ms(500); } }
    else if (same(m, "mem")) {                        // fill all of my 16 mb and check it
        volatile unsigned* a = (volatile unsigned*)0x04400000; int n = (0x04F00000 - 0x04400000) / 4;
        for (int i = 0; i < n; i++) a[i] = (unsigned)i * 2654435761u;
        for (int i = 0; i < n; i++) if (a[i] != (unsigned)i * 2654435761u) { print("memory check failed\n"); return 1; }
        print("11 mb written and read back fine\n");
    }
    else if (same(m, "gui")) {
        static unsigned px[320 * 200];
        open_window(320, 200, "kxtest gui");
        for (int f = 0;; f++) { fill_rect(px, 320, 200, 0, 0, 320, 200, 0x202020); fill_rect(px, 320, 200, f % 280, 80, 40, 40, 0x62A0EA); present(px); sleep_ms(30); }
    }
    else { print("usage: kxtest crash|kread|kwrite|other|badptr|badstr|badsys|badwin|loop|spin [name]|mem|gui\n"); return 1; }
    print("(still alive)\n");
    return 0;
}
