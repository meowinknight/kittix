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
    // what a whole desktop needs on top (desktop/). new fields only ever go at the end of a struct and new
    // calls at the end of this list: kernel and desktop are updated separately
    SYS_WM_MEM = 21,     // () -> bytes of extra memory at WM_MEM_AT, zeroed
    SYS_WM_MODE = 22,    // (width, height, 1 = only ask) -> 0, -1 = the display can't
    SYS_WM_POINTER = 23, // (shape WP_..., speed 1..10, acceleration 1 = off, 2 = on)   -1 (acceleration: 0) = as it is
    SYS_WM_LOGIN = 24,   // (name, password) -> 0, -1 = wrong. until somebody is logged in, files, programs and the network are refused
    SYS_WM_INFO = 25,    // (struct wm_info*)
    SYS_WM_SHELL = 26,   // (command line, out, max)               runs it in the kernel's shell; its text goes to out, 0-terminated
    SYS_WM_JOB = 27,     // (int* downloaded) -> 1 = that command is still running, 0 = done
    SYS_WM_FILES = 28,   // (struct wm_file*, max, version) -> how many (every file, depth first), -1 = no change since version
    SYS_WM_FILEOP = 29,  // (WF_..., path, name)
    SYS_WM_FETCH = 30,   // (struct wm_fetch*, or 0 = stop)        a web page or file, in the background
    SYS_WM_FETCHED = 31, // (struct wm_fetched*) -> 1 = still loading
    SYS_WM_PICS = 32,    // (struct Pic*, max) -> how many         pictures on fat partitions
    SYS_WM_PIC = 33,     // (struct Pic*, buffer, max) -> its size, -1 = can't
    SYS_WM_PKGS = 34,    // (struct pkg_row*, max) -> how many
    SYS_WM_LAST = 34,
    // more for every program
    SYS_LISTDIR = 64,    // (path, names, max) -> bytes all of them take, -1 = no such folder.  "file\nfolder/\n", 0-terminated, as many as fit
    SYS_MAKEDIR = 65,    // (path) -> 0, -1 = can't
    SYS_REMOVE = 66,     // (path) -> 0, -1 = can't           a file, or a folder with all that is in it
    SYS_TIME = 67,       // () -> seconds since 1970
    SYS_GETCWD = 68,     // (path, max) -> its length, -1 = too long       the folder the shell is in
    SYS_FETCH = 69       // (struct fetch*) -> bytes, -1 = failed           waits for it
};
// downloads url (http or https) into buf; post: text to send, or 0. https needs twice the room. err: why it failed
struct fetch { const char *url, *post; char* buf; int max; char* err; };   // err: 128 bytes
#define WM_MEM_AT 0x10000000
enum { net_url_max = 1024 };            // every url buffer: a redirect writes the new address into it
enum { WP_ARROW, WP_EW, WP_NS, WP_NWSE, WP_NESW, WP_HAND };
enum { WF_FILE, WF_DIR, WF_DELETE, WF_RENAME,   // make name in folder path; delete path; path gets a new name
       WF_CAN_WRITE, WF_CAN_DELETE,             // 0 = yes
       WF_MOVE, WF_COPY };                      // path, and everything in it, becomes name: a whole path that isn't there yet
struct wm_info {
    int logged, user, superuser;        // logged: 0 = nobody yet
    char name[32], home[64], cwd[256], prompt[32];   // prompt: "~", "/" or the folder's name
    int hour, min, day, month, year;
    unsigned ms_lo, ms_hi;              // milliseconds since 1970
    unsigned heap_used, heap_size, free_mem;         // bytes
    int programs, programs_max;
    int mouse, phone;                   // phone: how often one connected to `remote`
    int ndisks; struct { char name[16], model[41]; unsigned mb; } disk[4];
    char cpu[64], version[16], newest[16], warning[128];   // newest: a newer kittix
    int newer;                          // 0 none known, 1 out, 2 installed and waiting for a restart
};
struct wm_file { unsigned id, gen, len; unsigned char depth, is_dir, sys, binary; char name[32]; };   // gen: changes when id is deleted
struct wm_fetch { char url[net_url_max]; char* buf; int max, page; const char* body; };   // page: one the user opened (cookies). body: a form to post, or 0
struct wm_fetched { char url[net_url_max]; int len; unsigned got; char err[128]; };       // url: after redirects. len: -1 = failed
struct Pic { char name[64]; int part; unsigned clus, size; };
struct pkg_row { char name[32], inst[32], avail[32], desc[96]; int newer; };   // inst / avail: "" = not installed / not in the repository

enum { WM_KEY = 1,       // a = key
       WM_MOUSE,         // a, b = x, y on the screen; c = buttons (1 left, 2 right, 4 middle) + keys held down (16 shift, 32 ctrl); d = wheel, + = down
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
