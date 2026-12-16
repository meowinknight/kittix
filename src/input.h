// input.h - ps/2 keyboard + mouse, interrupt driven, used only while the gui runs.
// the text shell keeps its own polling keyboard code; input_open() takes the
// controller over and input_close() hands it back.
#pragma once
#include "io.h"

// key codes returned by input_key(). values below 256 are plain ascii.
#define KEY_LEFT  1000
#define KEY_RIGHT 1001
#define KEY_UP    1002
#define KEY_DOWN  1003
#define KEY_DEL   1004
#define KEY_HOME  1005
#define KEY_END   1006
#define KEY_PGUP  1007
#define KEY_PGDN  1008

#define wk_f(n)    (2000 + (n))   // function key n (1..12)
#define wk_cf(n)   (2100 + (n))   // ctrl+fn  : switch desktop
#define wk_sf(n)   (2200 + (n))   // shift+fn : send window to desktop
#define wk_ctrl_s  3001
#define wk_ctrl(c) (3100 + (c))   // ctrl + another letter, e.g. wk_ctrl('f')
#define wk_shift(k) ((k) + 100)   // shift + an arrow, home, end, page up / down (KEY_*): selects text
#define wk_alt_tab 3002   // alt+tab (again: next window)
#define wk_alt_up  3003   // alt let go
#define wk_ca(c)   (3300 + (c))   // ctrl + alt + a letter
#define wk_ctrl_tab 3007  // ctrl+tab: next tab
#define wk_print   3004   // print screen. +1 with shift, +2 with alt

// one decoded mouse packet. dy is already flipped so that down = positive.
struct mouse_evt {
    int dx, dy;
    int buttons;                  // bit0 left, bit1 right, bit2 middle
    int dz;                       // scroll wheel: + = towards you (scroll down)
};

int  input_open(void);            // returns 1 if a mouse answered, 0 if keyboard only
void input_close(void);
int  input_key(void);             // 0 when nothing is pending
int  input_mods(void);            // what is held down: 16 shift, 32 ctrl
int  input_mouse(struct mouse_evt* e); // 1 and fills e when a full packet is ready

// usb.c turns usb reports into ps/2 bytes and pushes them in here
void input_feed_key(uint8_t scancode);
void input_feed_mouse(int dx, int dy, int buttons, int dz);   // dy: down = positive, dz: + = scroll down
int  input_raw_key(void);         // shell: next queued usb scancode, -1 if none
