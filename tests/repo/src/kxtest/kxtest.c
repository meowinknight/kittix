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
    else if (same(m, "wm")) {                         // as a normal program: every call refused. as `wm kxtest wm`: bad values refused
        static struct wm_event e; static struct wm_draw d; static unsigned px[64]; int a, b, bad = 0;
        int real = sys3(SYS_WM_SCREEN, (int)&a, (int)&b, 0) == 0;
        #define NO(n, x, y, z) if (sys3(n, (int)(x), (int)(y), (int)(z)) != -1) { bad++; print("call "); print_int(n); print(" was not refused\n"); }
        NO(SYS_WM_SCREEN, 0x00100000, &b, 0)
        NO(SYS_WM_SHOW, 0x04FFFF00, 0, 10 | 10 << 16)
        NO(SYS_WM_SHOW, 0x00100000, 0, 10 | 10 << 16)
        NO(SYS_WM_EVENT, 0x00100000, 0, 0)
        NO(SYS_WM_EVENT, 0x04FFFFF0, 0, 0)
        NO(SYS_WM_RUN, 0x00100000, 0, 0)
        NO(SYS_WM_RUN, "nosuchprogram", 0, 0)
        NO(SYS_WM_DRAW, 0x00100000, 0, 0)
        NO(SYS_WM_SENDKEY, 999, 'a', 0)
        NO(SYS_WM_SENDKEY, -1, 'a', 0)
        NO(SYS_WM_POINT, 15, 0, 1)
        NO(SYS_WM_KILL, 0, 0, 0)                      // itself, when it's the window manager
        NO(SYS_WM_LAST + 1, 0, 0, 0)
        if (!real) for (int n = SYS_WM_MEM; n <= SYS_WM_LAST; n++) NO(n, 0, 0, 0)
        if (real) {                                   // a real window, drawn into the wrong places
            static char buf[4096]; static struct wm_fetch f = { "http://10.0.2.2/", (char*)0x00100000, 4096, 0, 0 }; static struct Pic pic = { "x.jpg", 0, 2, 4096 };
            unsigned top = WM_MEM_AT + (unsigned)sys3(SYS_WM_MEM, 0, 0, 0);
            *(volatile char*)(top - 1) = 1;           // all of it is mine
            NO(SYS_WM_SHOW, top - 16, 0, 10 | 10 << 16)
            NO(SYS_WM_MODE, 0, 0, 0)
            NO(SYS_WM_MODE, 100000, 100000, 1)
            NO(SYS_WM_LOGIN, 0x00100000, 0x00100000, 0)
            NO(SYS_WM_INFO, 0x00100000, 0, 0)
            NO(SYS_WM_INFO, top - 16, 0, 0)
            NO(SYS_WM_SHELL, "ls", 0x00100000, 100)
            NO(SYS_WM_SHELL, "ls", buf, 0x7FFFFFFF)
            NO(SYS_WM_JOB, 0x00100000, 0, 0)
            NO(SYS_WM_FILES, 0x00100000, 100, 0)
            NO(SYS_WM_FILES, buf, 0x10000000, 0)
            NO(SYS_WM_FILEOP, WF_DELETE, "/", 0)
            NO(SYS_WM_FILEOP, WF_RENAME, "/", "x")
            NO(SYS_WM_FILEOP, WF_FILE, "/tmp", "a/b")
            NO(SYS_WM_FILEOP, WF_FILE, "/tmp", "..")
            NO(SYS_WM_FILEOP, WF_FILE, "/tmp", "a name that is far longer than the 31 letters allowed")
            NO(SYS_WM_FILEOP, 99, "/tmp", "x")
            NO(SYS_WM_FETCH, &f, 0, 0)
            f.buf = buf; f.body = (char*)0x00100000; NO(SYS_WM_FETCH, &f, 0, 0)
            NO(SYS_WM_FETCHED, buf, 0, 0)             // nothing is loading
            NO(SYS_WM_PICS, 0x00100000, 8, 0)
            NO(SYS_WM_PIC, &pic, buf, 4096)           // not one from the list
            NO(SYS_WM_PKGS, 0x00100000, 8, 0)
            int id = sys3(SYS_WM_RUN, (int)"kxtest gui", 0, 0);
            for (int i = 0; i < 500 && e.type != WM_PAINT; i++) sys3(SYS_WM_EVENT, (int)&e, 20, 0);
            d.win = id; d.px = px; d.w = d.h = 8; d.right = d.bottom = 1 << 30; d.left = d.top = -(1 << 30);
            if (e.type != WM_PAINT || sys3(SYS_WM_DRAW, (int)&d, 0, 0)) { bad++; print("a good draw failed\n"); }
            for (int i = 0; i < 64; i++) if (px[i] != 0x202020) { bad++; print("drawn wrong\n"); break; }
            d.px = (unsigned*)0x00100000; NO(SYS_WM_DRAW, &d, 0, 0)
            d.px = px; d.w = d.h = 0x8000; NO(SYS_WM_DRAW, &d, 0, 0)
            d.w = d.h = 8; d.x = -2000000000; NO(SYS_WM_DRAW, &d, 0, 0)
            d.x = 0; d.win = -1; NO(SYS_WM_DRAW, &d, 0, 0)
        }
        print(real ? "window manager calls: " : "window manager calls from a normal program: ");
        print(bad ? "FAILED\n" : "all refused, as they should be\n");
    }
    else if (same(m, "flood")) for (int i = 0; i < 3000; i++) { print("line "); print_int(i); print(" of a lot of text\n"); }
    else if (argc < 2 && sys3(SYS_WM_SCREEN, (int)&argc, (int)&argv, 0) == 0) {   // installed as /usr/bin/desktop: at the login screen nothing is allowed yet
        static char buf[4096]; int bad = 0;
        static struct wm_info in; static struct wm_fetch f = { "http://10.0.2.2/", buf, 4096, 0, 0 };
        sys3(SYS_WM_INFO, (int)&in, 0, 0);
        NO(SYS_WM_LOGIN, "root", "wrong", 0)
        NO(SYS_WM_LOGIN, "nobody", "", 0)
        NO(SYS_WM_RUN, "paint", 0, 0)
        NO(SYS_WM_SHELL, "ls", buf, 4096)
        NO(SYS_WM_FILES, buf, 10, 0)
        NO(SYS_WM_FILEOP, WF_FILE, "/tmp", "x")
        NO(SYS_WM_FETCH, &f, 0, 0)
        NO(SYS_WM_PKGS, buf, 1, 0)
        NO(SYS_READFILE, "/etc/passwd", buf, 4096)
        NO(SYS_READFILE, "/etc/pkg.conf", buf, 4096)
        NO(SYS_WRITEFILE, "/tmp/x", buf, 1)
        NO(SYS_WRITEFILE, "/etc/wm.conf", buf, 1)
        if (in.logged || in.name[0] || in.home[0]) { bad++; print("it says who is logged in\n"); }
        print(bad ? "before login: FAILED\n" : "before login: all refused, as they should be\n");
    }
    else { print("usage: kxtest crash|kread|kwrite|other|badptr|badstr|badsys|badwin|loop|spin [name]|mem|gui|wm|flood\n"); return 1; }
    print("(still alive)\n");
    return 0;
}
