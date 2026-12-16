// gfx.h - the display: 32 bits per pixel, linear framebuffer, any bochs-vbe mode
// up to 1920x1080 (the resolution can be changed while it is open). drawing is the desktop's business (desktop/draw.c).
//
// pictures arrive in a back buffer in ram. gfx_present() copies a
// rectangle of it to the real framebuffer, then puts the mouse cursor on top.
// colours are 0x00rrggbb.
#pragma once
#include "io.h"

// biggest supported mode. the back buffer is sized for it once, at build time.
enum { gfx_max_w = 1920, gfx_max_h = 1080 };

// the current mode. these change when gfx_open() / gfx_set_mode() succeed, so
// never cache them in an enum or a static initialiser.
extern int gfx_w, gfx_h;

// cursor shapes for gfx_cursor()
enum { cur_arrow = 0, cur_ew, cur_ns, cur_nwse, cur_nesw, cur_hand, cur_shapes };

int  gfx_open(int w, int h);      // find the display, switch it to w x h graphics. 1 = ok
int  gfx_set_mode(int w, int h);  // change resolution while open (back buffer is cleared). 1 = ok
int  gfx_mode_ok(int w, int h);   // would this mode fit in the card's video memory?
void gfx_close(void);             // back to the text screen (safe to call twice)

// uefi has no text mode. if the bootloader handed us a framebuffer (multiboot info),
// remember it: the console is then drawn into it and wm uses it. 1 = using it
int  gfx_use_boot_fb(uint32_t magic, uint32_t info);
void gfx_con_draw(const uint16_t* cells, int row, int col, int cursor_on);   // 80x25 vga cells -> framebuffer
int  gfx_is_open(void);

void gfx_present(int x, int y, int w, int h);     // back buffer -> screen (+ cursor)
void gfx_put(int x, int y, int w, int h, const uint32_t* px);   // part of a screen-sized picture: back buffer + screen
uint32_t* gfx_back(void);                         // the back buffer itself: gfx_w pixels per row
void gfx_cursor(int x, int y, int shape);         // move / redraw the mouse cursor
