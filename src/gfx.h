// gfx.h - pixel graphics: 32 bits per pixel, linear framebuffer, any bochs-vbe mode
// up to 1920x1080 (the resolution can be changed while the desktop is running).
//
// everything is drawn into a back buffer in ram. gfx_present() copies a
// rectangle of it to the real framebuffer, then puts the mouse cursor on top.
// colours are 0x00rrggbb.
#pragma once
#include "io.h"

// biggest supported mode. the back buffer is sized for it once, at build time.
enum { gfx_max_w = 1920, gfx_max_h = 1080 };

// the current mode. these change when gfx_open() / gfx_set_mode() succeed, so
// never cache them in an enum or a static initialiser.
extern int gfx_w, gfx_h;

#define gfx_none 0xFF000000u      // "no colour": used as a transparent text background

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

// clipping: everything below only touches pixels inside the current clip
void gfx_clip_reset(void);
void gfx_clip_push(int x, int y, int w, int h);   // intersect with the current clip
void gfx_clip_pop(void);

void gfx_fill(int x, int y, int w, int h, uint32_t c);
void gfx_hline(int x, int y, int w, uint32_t c);
void gfx_blit(int x, int y, int w, int h, const uint32_t* px, int stride);   // unscaled copy (clipped)
void gfx_blend(int x, int y, int w, int h, uint32_t c, int alpha);         // c over the area, alpha 0..256
// a coverage mask (0..255 per pixel, mw x mh) scaled smoothly to w x h, painted in colour c
void gfx_mask(int x, int y, int w, int h, const uint8_t* m, int mw, int mh, uint32_t c, int alpha);
uint32_t gfx_mix(uint32_t a, uint32_t b, int al);                          // a -> b, al 0..256
int gfx_isqrt(int v);

// smooth (anti-aliased) shapes for icons. positions and sizes are in 1/16 pixel.
// rounded rectangle, vertical gradient top -> bot; soft = edge width (16 = crisp, more = blurred shadow)
void gfx_rrect16(int x, int y, int w, int h, int r, uint32_t top, uint32_t bot, int alpha, int soft);
void gfx_ring16(int cx, int cy, int r, int t, uint32_t c, int alpha);       // circle outline, t thick
void gfx_line16(int x0, int y0, int x1, int y1, int w, uint32_t c, int alpha);   // round-ended, w thick
void gfx_image(int x, int y, int w, int h, const uint32_t* px, int sw, int sh);   // scaled to w x h
void gfx_vline(int x, int y, int h, uint32_t c);
void gfx_frame(int x, int y, int w, int h, uint32_t c);          // 1px outline
void gfx_line(int x0, int y0, int x1, int y1, uint32_t c);
void gfx_vgradient(int x, int y, int w, int h, uint32_t top, uint32_t bottom);
void gfx_bevel(int x, int y, int w, int h, uint32_t hi, uint32_t lo);  // 1px raised ring

// text is smooth (anti-aliased, from tools/makefont.ps1). gfx_text: the proportional ui font (lato) on a
// 16 px line; gfx_glyph / gfx_text_mono: cascadia mono in 8x16 cells (terminals, the web page grid)
enum { font_ui = 0, font_bold, font_mono, font_med, font_big,
       font_w13, font_w16, font_w16b, font_w19b, font_w24b, font_w30b, font_wmono };   // the browser's (bold: b)
int  gfx_text(int x, int y, const char* s, uint32_t fg, uint32_t bg);  // returns pixel width
int  gfx_text_w(const char* s);
int  gfx_text_font(int font, int x, int y, const char* s, uint32_t fg);  // y: top of the font's cell
int  gfx_text_font_w(int font, const char* s);
int  gfx_font_h(int font);                                              // cell height in pixels
int  gfx_font_base(int font);                                           // the baseline, from the cell's top
int  gfx_adv(int font, uint8_t c);                                      // one character's width in 1/64 px
void gfx_char(int font, int pen, int y, uint8_t c, uint32_t fg, int ital);   // at pen (1/64 px); ital: slanted
int  gfx_text_mono(int x, int y, const char* s, uint32_t fg, uint32_t bg);   // 8 px per character
int  gfx_text_scaled(int x, int y, const char* s, uint32_t fg, int scale);   // the old bitmap font, scaled
void gfx_glyph(int x, int y, char ch, uint32_t fg, uint32_t bg);

void gfx_present(int x, int y, int w, int h);     // back buffer -> screen (+ cursor)
uint32_t* gfx_back(void);                         // the back buffer itself: gfx_w pixels per row (wm's 3d effects)
void gfx_cursor(int x, int y, int shape);         // move / redraw the mouse cursor
