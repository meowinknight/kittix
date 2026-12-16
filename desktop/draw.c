// draw.c - drawing into the desktop's own picture of the screen: shapes, scaled pictures, smooth text.
// os.c shows the parts that changed (gfx_present). colours are 0x00rrggbb.
#include "gfx.h"

void* memcpy(void* dst, const void* src, size_t n);
extern const unsigned char font8x16[95][16];
int gfx_w = 1024, gfx_h = 768;
static uint32_t bb[gfx_max_w * gfx_max_h] __attribute__((aligned(16)));   // back buffer (8 mb)
uint32_t* gfx_back(void) { return bb; }
static int cx0 = 0, cy0 = 0, cx1 = gfx_max_w, cy1 = gfx_max_h;
static int clip_stack[8][4];
static int clip_depth = 0;
void gfx_clip_reset(void) { cx0 = 0; cy0 = 0; cx1 = gfx_w; cy1 = gfx_h; clip_depth = 0; }

void gfx_clip_push(int x, int y, int w, int h) {
    if (clip_depth < 8) {
        clip_stack[clip_depth][0] = cx0; clip_stack[clip_depth][1] = cy0;
        clip_stack[clip_depth][2] = cx1; clip_stack[clip_depth][3] = cy1;
        clip_depth++;
    }
    if (x > cx0) cx0 = x;
    if (y > cy0) cy0 = y;
    if (x + w < cx1) cx1 = x + w;
    if (y + h < cy1) cy1 = y + h;
    if (cx1 < cx0) cx1 = cx0;
    if (cy1 < cy0) cy1 = cy0;
}

void gfx_clip_pop(void) {
    if (clip_depth == 0) return;
    clip_depth--;
    cx0 = clip_stack[clip_depth][0]; cy0 = clip_stack[clip_depth][1];
    cx1 = clip_stack[clip_depth][2]; cy1 = clip_stack[clip_depth][3];
}

// ---------------------------------------------------------------- primitives
void gfx_fill(int x, int y, int w, int h, uint32_t c) {
    int x1 = x + w, y1 = y + h;
    if (x < cx0) x = cx0;
    if (y < cy0) y = cy0;
    if (x1 > cx1) x1 = cx1;
    if (y1 > cy1) y1 = cy1;
    if (x1 <= x || y1 <= y) return;
    for (int r = y; r < y1; r++) {
        uint32_t* p = bb + r * gfx_w + x;
        int n = x1 - x;
        __asm__ volatile("rep stosl" : "+D"(p), "+c"(n) : "a"(c) : "memory");
    }
}

// draws an sw x sh picture scaled (nearest pixel) to w x h at x, y
void gfx_image(int x, int y, int w, int h, const uint32_t* px, int sw, int sh) {
    int x0 = x < cx0 ? cx0 : x, y0 = y < cy0 ? cy0 : y, x1 = x + w > cx1 ? cx1 : x + w, y1 = y + h > cy1 ? cy1 : y + h;
    if (x1 <= x0 || y1 <= y0 || w <= 0 || h <= 0) return;
    for (int r = y0; r < y1; r++) {
        const uint32_t* src = px + (r - y) * sh / h * sw;
        uint32_t* d = bb + r * gfx_w;
        for (int c = x0; c < x1; c++) d[c] = src[(c - x) * sw / w];
    }
}

void gfx_hline(int x, int y, int w, uint32_t c) { gfx_fill(x, y, w, 1, c); }

void gfx_blit(int x, int y, int w, int h, const uint32_t* px, int stride) {
    int x0 = x < cx0 ? cx0 : x, y0 = y < cy0 ? cy0 : y, x1 = x + w > cx1 ? cx1 : x + w, y1 = y + h > cy1 ? cy1 : y + h;
    for (int r = y0; r < y1; r++) {
        const uint32_t* s = px + (r - y) * stride + (x0 - x);
        uint32_t* d = bb + r * gfx_w + x0;
        for (int i = 0; i < x1 - x0; i++) d[i] = s[i];
    }
}

uint32_t gfx_mix(uint32_t a, uint32_t b, int al) {
    uint32_t u = (uint32_t)al, v = 256 - u;
    return (((a & 0xFF00FFu) * v + (b & 0xFF00FFu) * u) >> 8 & 0xFF00FFu) | (((a & 0xFF00u) * v + (b & 0xFF00u) * u) >> 8 & 0xFF00u);
}

void gfx_blend(int x, int y, int w, int h, uint32_t c, int alpha) {
    int x0 = x < cx0 ? cx0 : x, y0 = y < cy0 ? cy0 : y, x1 = x + w > cx1 ? cx1 : x + w, y1 = y + h > cy1 ? cy1 : y + h;
    for (int r = y0; r < y1; r++)
        for (uint32_t* d = bb + r * gfx_w + x0, *e = d + (x1 - x0); d < e; d++) *d = gfx_mix(*d, c, alpha);
}

int gfx_isqrt(int v) {
    int r = 0;
    for (int b = 1 << 30; b; b >>= 2) if (r + b <= v) { v -= r + b; r = (r >> 1) + b; } else r >>= 1;
    return r;
}

// pixels a shape (1/16-pixel box x, y, w, h, grown by m) touches, cut to the clip; 0 if none
static int box16(int x, int y, int w, int h, int m, int* px0, int* py0, int* px1, int* py1) {
    *px0 = (x - m) >> 4; *py0 = (y - m) >> 4; *px1 = (x + w + m + 15) >> 4; *py1 = (y + h + m + 15) >> 4;
    if (*px0 < cx0) *px0 = cx0;
    if (*py0 < cy0) *py0 = cy0;
    if (*px1 > cx1) *px1 = cx1;
    if (*py1 > cy1) *py1 = cy1;
    return *px1 > *px0 && *py1 > *py0;
}
static void cover(int px, int py, int d, int soft, uint32_t c, int alpha) {   // d: distance outside the edge, 1/16 px
    int cov = (soft / 2 - d) * 256 / soft;
    if (cov <= 0) return;
    if (cov > 256) cov = 256;
    uint32_t* p = bb + py * gfx_w + px;
    *p = gfx_mix(*p, c, cov * alpha >> 8);
}

void gfx_rrect16(int x, int y, int w, int h, int r, uint32_t top, uint32_t bot, int alpha, int soft) {
    int px0, py0, px1, py1, hw = w / 2, hh = h / 2;
    if (r > hw) r = hw;
    if (r > hh) r = hh;
    if (!box16(x, y, w, h, soft, &px0, &py0, &px1, &py1)) return;
    for (int py = py0; py < py1; py++) {
        int fy = (py * 16 + 8 - y) * 256 / (h ? h : 1);
        uint32_t c = top == bot ? top : gfx_mix(top, bot, fy < 0 ? 0 : fy > 256 ? 256 : fy);
        int dy = py * 16 + 8 - (y + hh);
        dy = (dy < 0 ? -dy : dy) - (hh - r);
        for (int px = px0; px < px1; px++) {
            int dx = px * 16 + 8 - (x + hw);
            dx = (dx < 0 ? -dx : dx) - (hw - r);
            int d = dx > 0 && dy > 0 ? gfx_isqrt(dx * dx + dy * dy) - r : (dx > dy ? dx : dy) - r;
            cover(px, py, d, soft, c, alpha);
        }
    }
}

void gfx_ring16(int cx, int cy, int r, int t, uint32_t c, int alpha) {
    int px0, py0, px1, py1;
    if (!box16(cx - r, cy - r, 2 * r, 2 * r, t, &px0, &py0, &px1, &py1)) return;
    for (int py = py0; py < py1; py++)
        for (int px = px0; px < px1; px++) {
            int dx = px * 16 + 8 - cx, dy = py * 16 + 8 - cy, d = gfx_isqrt(dx * dx + dy * dy) - r;
            cover(px, py, (d < 0 ? -d : d) - t / 2, 16, c, alpha);
        }
}

void gfx_line16(int x0, int y0, int x1, int y1, int w, uint32_t c, int alpha) {
    int px0, py0, px1, py1, lx = x0 < x1 ? x0 : x1, ly = y0 < y1 ? y0 : y1;
    int bx = x1 - x0, by = y1 - y0, bb2 = bx * bx + by * by;
    if (!box16(lx, ly, x0 < x1 ? bx : -bx, y0 < y1 ? by : -by, w, &px0, &py0, &px1, &py1)) return;
    for (int py = py0; py < py1; py++)
        for (int px = px0; px < px1; px++) {
            int ax = px * 16 + 8 - x0, ay = py * 16 + 8 - y0;
            int t = bb2 ? (ax * bx + ay * by) * 256 / bb2 : 0;   // nearest point on the segment, 0..256
            if (t < 0) t = 0;
            if (t > 256) t = 256;
            int ex = ax - bx * t / 256, ey = ay - by * t / 256;
            cover(px, py, gfx_isqrt(ex * ex + ey * ey) - w / 2, 16, c, alpha);
        }
}

void gfx_mask(int x, int y, int w, int h, const uint8_t* m, int mw, int mh, uint32_t c, int alpha) {
    if (w <= 0 || h <= 0) return;
    int x0 = x < cx0 ? cx0 : x, y0 = y < cy0 ? cy0 : y, x1 = x + w > cx1 ? cx1 : x + w, y1 = y + h > cy1 ? cy1 : y + h;
    for (int r = y0; r < y1; r++) {
        int sy = ((r - y) * 2 + 1) * mh * 128 / h - 128;           // source position, 1/256 pixel
        if (sy < 0) sy = 0;
        int y_ = sy >> 8, fy = sy & 255, y2 = y_ + 1 < mh ? y_ + 1 : y_;
        for (int px = x0; px < x1; px++) {
            int sx = ((px - x) * 2 + 1) * mw * 128 / w - 128;
            if (sx < 0) sx = 0;
            int x_ = sx >> 8, fx = sx & 255, x2 = x_ + 1 < mw ? x_ + 1 : x_;
            int top = m[y_ * mw + x_] * (256 - fx) + m[y_ * mw + x2] * fx;          // bilinear
            int bot = m[y2 * mw + x_] * (256 - fx) + m[y2 * mw + x2] * fx;
            int cov = ((top >> 8) * (256 - fy) + (bot >> 8) * fy) >> 8;        // 0..255
            if (cov) bb[r * gfx_w + px] = gfx_mix(bb[r * gfx_w + px], c, (cov + (cov >> 7)) * alpha >> 8);
        }
    }
}
void gfx_vline(int x, int y, int h, uint32_t c) { gfx_fill(x, y, 1, h, c); }

void gfx_frame(int x, int y, int w, int h, uint32_t c) {
    gfx_hline(x, y, w, c);
    gfx_hline(x, y + h - 1, w, c);
    gfx_vline(x, y, h, c);
    gfx_vline(x + w - 1, y, h, c);
}

static void put(int x, int y, uint32_t c) {
    if (x >= cx0 && x < cx1 && y >= cy0 && y < cy1) bb[y * gfx_w + x] = c;
}

// bresenham
void gfx_line(int x0, int y0, int x1, int y1, uint32_t c) {
    int dx = x1 > x0 ? x1 - x0 : x0 - x1, sx = x0 < x1 ? 1 : -1;
    int dy = y1 > y0 ? y0 - y1 : y1 - y0, sy = y0 < y1 ? 1 : -1;   // dy is negative
    int err = dx + dy;
    for (;;) {
        put(x0, y0, c);
        if (x0 == x1 && y0 == y1) break;
        int e2 = 2 * err;
        if (e2 >= dy) { err += dy; x0 += sx; }
        if (e2 <= dx) { err += dx; y0 += sy; }
    }
}

void gfx_vgradient(int x, int y, int w, int h, uint32_t top, uint32_t bottom) {
    if (h <= 0) return;
    int r0 = (top >> 16) & 255, g0 = (top >> 8) & 255, b0 = top & 255;
    int r1 = (bottom >> 16) & 255, g1 = (bottom >> 8) & 255, b1 = bottom & 255;
    for (int i = 0; i < h; i++) {
        if (y + i < cy0 || y + i >= cy1) continue;
        int r = r0 + (r1 - r0) * i / h, g = g0 + (g1 - g0) * i / h, b = b0 + (b1 - b0) * i / h;
        gfx_fill(x, y + i, w, 1, (uint32_t)((r << 16) | (g << 8) | b));
    }
}

// light on the top + left, dark on the bottom + right
void gfx_bevel(int x, int y, int w, int h, uint32_t hi, uint32_t lo) {
    gfx_hline(x, y, w - 1, hi);
    gfx_vline(x, y, h - 1, hi);
    gfx_hline(x, y + h - 1, w, lo);
    gfx_vline(x + w - 1, y, h, lo);
}

// ---------------------------------------------------------------- text
static void draw_glyph(int x, int y, unsigned char ch, uint32_t fg, uint32_t bg, int scale) {
    if (x >= cx1 || y >= cy1 || x + 8 * scale <= cx0 || y + 16 * scale <= cy0) return;
    if (ch < 32 || ch > 126) ch = '?';
    const unsigned char* g = font8x16[ch - 32];
    if (scale == 1) {                                   // the common case, kept tight
        int c0 = x < cx0 ? cx0 - x : 0, c1 = x + 8 > cx1 ? cx1 - x : 8;
        for (int r = 0; r < 16; r++) {
            int py = y + r;
            if (py < cy0 || py >= cy1) continue;
            unsigned char bits = g[r];
            uint32_t* row = bb + py * gfx_w + x;
            if (bg == gfx_none) {
                if (!bits) continue;
                for (int c = c0; c < c1; c++) if (bits & (0x80 >> c)) row[c] = fg;
            } else {
                for (int c = c0; c < c1; c++) row[c] = (bits & (0x80 >> c)) ? fg : bg;
            }
        }
        return;
    }
    for (int r = 0; r < 16; r++) {
        unsigned char bits = g[r];
        for (int sy = 0; sy < scale; sy++) {
            int py = y + r * scale + sy;
            if (py < cy0 || py >= cy1) continue;
            uint32_t* row = bb + py * gfx_w;
            for (int c = 0; c < 8; c++) {
                uint32_t col = (bits & (0x80 >> c)) ? fg : bg;
                if (col == gfx_none) continue;
                for (int sx = 0; sx < scale; sx++) {
                    int px = x + c * scale + sx;
                    if (px >= cx0 && px < cx1) row[px] = col;
                }
            }
        }
    }
}

struct gglyph { short adv; signed char lb; unsigned char w; unsigned off; };
struct gfont { int h, base, first, n; const struct gglyph* g; const unsigned char* px; };
#include "font_data.h"
static const struct gfont* const fonts[] = { &F_ui, &F_bold, &F_mono, &F_med, &F_big, &F_w13, &F_w16, &F_w16b, &F_w19b, &F_w24b, &F_w30b, &F_wmono };

static const struct gglyph* glyph_of(const struct gfont* f, unsigned char ch) {
    int i = ch - f->first;
    if (i < 0 || i >= f->n) i = '?' - f->first;
    if (i < 0 || i >= f->n) i = 0;                    // the clock font has no '?'
    return &f->g[i];
}

// one glyph's coverage blended in fg, its cell's top-left at (x + bearing, top)
static void sglyph(const struct gfont* f, const struct gglyph* g, int x, int top, uint32_t fg) {
    x += g->lb;
    if (!g->w || x >= cx1 || top >= cy1 || x + g->w <= cx0 || top + f->h <= cy0) return;
    int c0 = x < cx0 ? cx0 - x : 0, c1 = x + g->w > cx1 ? cx1 - x : g->w;
    for (int r = 0; r < f->h; r++) {
        int py = top + r;
        if (py < cy0 || py >= cy1) continue;
        const unsigned char* src = f->px + g->off + r * g->w;
        uint32_t* row = bb + py * gfx_w + x;
        for (int c = c0; c < c1; c++) {
            int a = src[c];
            if (a) row[c] = a > 250 ? fg : gfx_mix(row[c], fg, a + (a >> 7));
        }
    }
}

int gfx_text_font(int font, int x, int y, const char* s, uint32_t fg) {
    const struct gfont* f = fonts[font];
    int pen = x * 64;                                 // advances add up in 1/64 px
    for (; *s; s++) {
        const struct gglyph* g = glyph_of(f, (unsigned char)*s);
        sglyph(f, g, (pen + 32) >> 6, y, fg);
        pen += g->adv;
    }
    return ((pen + 32) >> 6) - x;
}
int gfx_text_font_w(int font, const char* s) {
    const struct gfont* f = fonts[font];
    int w = 0;
    for (; *s; s++) w += glyph_of(f, (unsigned char)*s)->adv;
    return (w + 32) >> 6;
}
int gfx_font_h(int font) { return fonts[font]->h; }
int gfx_font_base(int font) { return fonts[font]->base; }
int gfx_adv(int font, uint8_t c) { return glyph_of(fonts[font], c)->adv; }
void gfx_char(int font, int pen, int y, uint8_t c, uint32_t fg, int ital) {
    const struct gfont* f = fonts[font];
    const struct gglyph* g = glyph_of(f, c);
    int x = (pen + 32) >> 6;
    if (!ital) { sglyph(f, g, x, y, fg); return; }
    for (int r = 0; r < f->h; ) {                     // in strips: a pixel further right every 5 rows up from the baseline
        int up = f->base - r, d = up > 0 ? (up + 4) / 5 : 0, e = r;
        while (e < f->h && (f->base - e > 0 ? (f->base - e + 4) / 5 : 0) == d) e++;
        gfx_clip_push(0, y + r, gfx_w, e - r);
        sglyph(f, g, x + d - 1, y, fg);
        gfx_clip_pop();
        r = e;
    }
}

void gfx_glyph(int x, int y, char ch, uint32_t fg, uint32_t bg) {
    if (bg != gfx_none) gfx_fill(x, y, 8, 16, bg);
    sglyph(&F_mono, glyph_of(&F_mono, (unsigned char)ch), x, y, fg);
}
int gfx_text_mono(int x, int y, const char* s, uint32_t fg, uint32_t bg) {
    int x0 = x;
    for (; *s; s++, x += 8) gfx_glyph(x, y, *s, fg, bg);
    return x - x0;
}

int gfx_text(int x, int y, const char* s, uint32_t fg, uint32_t bg) {
    if (bg != gfx_none) gfx_fill(x, y, gfx_text_w(s), 16, bg);
    return gfx_text_font(font_ui, x, y + 12 - F_ui.base, s, fg);   // baseline 12 px down, like the old font
}

int gfx_text_scaled(int x, int y, const char* s, uint32_t fg, int scale) {
    if (scale == 1) return gfx_text_mono(x, y, s, fg, gfx_none);   // normal size: the smooth mono font
    int x0 = x;
    for (; *s; s++, x += 8 * scale) draw_glyph(x, y, (unsigned char)*s, fg, gfx_none, scale);
    return x - x0;
}

int gfx_text_w(const char* s) { return gfx_text_font_w(font_ui, s); }
