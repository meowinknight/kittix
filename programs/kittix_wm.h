// everything a window manager needs, on top of kittix.h. a window manager is a program like any other, started
// from the text shell with `wm <name>`; started any other way wm_screen() returns -1. repository/src/tile/tile.c is a small
// complete one.
//
// it keeps a picture of the whole screen in its own memory, draws in that, and shows the parts that changed
// (wm_show). programs it starts (wm_run) send it text and pictures as events; it passes them keys and the
// pointer. the kernel draws the pointer itself. f10 always ends the window manager: it never arrives as a key.
#pragma once
#include "kittix.h"

static inline int wm_screen(int* w, int* h) { return sys3(SYS_WM_SCREEN, (int)w, (int)h, 0); }
static inline int wm_show(const unsigned* px, int x, int y, int w, int h) { return sys3(SYS_WM_SHOW, (int)px, x | y << 16, w | h << 16); }
static inline int wm_event(struct wm_event* e, int ms) { return sys3(SYS_WM_EVENT, (int)e, ms, 0); }   // waits up to ms
static inline int wm_run(const char* cmd) { return sys3(SYS_WM_RUN, (int)cmd, 0, 0); }
static inline int wm_draw(const struct wm_draw* d) { return sys3(SYS_WM_DRAW, (int)d, 0, 0); }
static inline int wm_key(int win, int key) { return sys3(SYS_WM_SENDKEY, win, key, 0); }
static inline int wm_point(int win, int x, int y, int buttons) { return sys3(SYS_WM_POINT, win, x | y << 16, buttons); }
static inline int wm_kill(int win) { return sys3(SYS_WM_KILL, win, 0, 0); }

// keys a program never sees by itself
#define KEY_F(n)    (2000 + (n))     // f1..f12
#define KEY_ALT_TAB 3002
#define KEY_ALT_UP  3003             // alt let go
