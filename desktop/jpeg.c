// baseline jpeg decoder for the web browser: huffman, any h/v sampling up to 2x2, restart markers,
// grey or ycbcr. integer only (no fpu in the kernel). chroma is upsampled by nearest neighbour.
// shortcut: no progressive or arithmetic-coded jpeg; frogfind's thumbnails are all baseline
#include <stdint.h>
#include "jpeg.h"

struct huff { uint8_t val[256]; int maxcode[18], valptr[17], mincode[17]; };

static const uint8_t zigzag[64] = {
    0, 1, 8, 16, 9, 2, 3, 10, 17, 24, 32, 25, 18, 11, 4, 5, 12, 19, 26, 33, 40, 48, 41, 34, 27, 20, 13, 6, 7, 14, 21, 28,
    35, 42, 49, 56, 57, 50, 43, 36, 29, 22, 15, 23, 30, 37, 44, 51, 58, 59, 52, 45, 38, 31, 39, 46, 53, 60, 61, 54, 47, 55, 62, 63,
};
// idct[x][u] = 4096 * C(u) * cos((2x+1) u pi / 16) / 2
static const int idct[8][8] = {
    {1448, 2009, 1892, 1703, 1448, 1138, 784, 400},
    {1448, 1703, 784, -400, -1448, -2009, -1892, -1138},
    {1448, 1138, -784, -2009, -1448, 400, 1892, 1703},
    {1448, 400, -1892, -1138, 1448, 1703, -784, -2009},
    {1448, -400, -1892, 1138, 1448, -1703, -784, 2009},
    {1448, -1138, -784, 2009, -1448, -400, 1892, -1703},
    {1448, -1703, 784, 400, -1448, 2009, -1892, 1138},
    {1448, -2009, 1892, -1703, 1448, -1138, 784, -400},
};

static struct {
    const uint8_t* d; int n, pos;
    uint32_t bits; int nbits;
    uint16_t q[4][64];
    struct huff h[2][4];                              // [dc/ac][table]
    int ncomp, hmax, vmax, restart;
    struct { int id, h, v, tq, td, ta, pred; uint8_t px[16 * 16]; } c[3];
} J;

static int byte_at(void) {                            // next entropy-coded byte; 0xFF00 -> 0xFF, markers -> 0s
    if (J.pos >= J.n) return 0;
    int b = J.d[J.pos];
    if (b == 0xFF) {
        int nx = J.pos + 1 < J.n ? J.d[J.pos + 1] : 0;
        if (nx == 0) { J.pos += 2; return 0xFF; }
        return 0;                                     // a marker: don't eat it, feed zeros
    }
    J.pos++;
    return b;
}
static int getbits(int k) {
    while (J.nbits < k) { J.bits = (J.bits << 8) | (uint32_t)byte_at(); J.nbits += 8; }
    J.nbits -= k;
    return (int)((J.bits >> J.nbits) & ((1u << k) - 1));
}
static int decode(const struct huff* h) {
    int code = 0;
    for (int l = 1; l <= 16; l++) {
        code = (code << 1) | getbits(1);
        if (code <= h->maxcode[l]) return h->val[h->valptr[l] + code - h->mincode[l]];
    }
    return -1;
}
static int extend(int v, int k) { return v < (1 << (k - 1)) ? v - (1 << k) + 1 : v; }

static void build(struct huff* h, const uint8_t* counts, const uint8_t* vals) {
    int code = 0, k = 0;
    for (int l = 1; l <= 16; l++) {
        h->valptr[l] = k; h->mincode[l] = code;
        for (int i = 0; i < counts[l - 1]; i++) { h->val[k] = vals[k]; k++; code++; }
        h->maxcode[l] = counts[l - 1] ? code - 1 : -1;
        code <<= 1;
    }
}

static uint8_t clamp(int v) { return v < 0 ? 0 : v > 255 ? 255 : (uint8_t)v; }

// one 8x8 block of component ci into its px plane at (bx, by)
static int block(int ci, int bx, int by) {
    int coef[64] = {0}, t;
    struct huff* dc = &J.h[0][J.c[ci].td];
    struct huff* ac = &J.h[1][J.c[ci].ta];
    if ((t = decode(dc)) < 0) return -1;
    J.c[ci].pred += t ? extend(getbits(t), t) : 0;
    const uint16_t* q = J.q[J.c[ci].tq];
    coef[0] = J.c[ci].pred * q[0];
    for (int k = 1; k < 64;) {
        int rs = decode(ac);
        if (rs < 0) return -1;
        int r = rs >> 4, s = rs & 15;
        if (!s) { if (r != 15) break; k += 16; continue; }
        k += r;
        if (k > 63) return -1;
        coef[zigzag[k]] = extend(getbits(s), s) * q[k];
        k++;
    }
    int tmp[64];
    for (int y = 0; y < 8; y++)                       // rows: frequency u -> x
        for (int x = 0; x < 8; x++) {
            int s = 0;
            for (int u = 0; u < 8; u++) s += idct[x][u] * coef[y * 8 + u];
            tmp[y * 8 + x] = s >> 8;                  // keep 4 extra bits
        }
    for (int x = 0; x < 8; x++)                       // columns
        for (int y = 0; y < 8; y++) {
            int s = 0;
            for (int v = 0; v < 8; v++) s += idct[y][v] * tmp[v * 8 + x];
            J.c[ci].px[(by + y) * 16 + bx + x] = clamp((s >> 16) + 128);
        }
    return 0;
}

int jpeg_decode(const uint8_t* d, int n, uint32_t* out, int max_px, int* w, int* h) {
    J.d = d; J.n = n; J.pos = 2; J.ncomp = 0; J.restart = 0;
    *w = *h = 0;
    if (n < 4 || d[0] != 0xFF || d[1] != 0xD8) return -1;
    while (J.pos + 4 <= n) {
        if (d[J.pos] != 0xFF) { J.pos++; continue; }
        int m = d[J.pos + 1];
        if (m == 0xFF) { J.pos++; continue; }
        int len = d[J.pos + 2] << 8 | d[J.pos + 3], s = J.pos + 4, e = J.pos + 2 + len;
        if (e > n) return -1;
        if (m == 0xDB) {                              // quantisation tables
            for (int p = s; p + 65 <= e;) {
                int t = d[p] & 3, wide = d[p] >> 4; p++;
                for (int k = 0; k < 64; k++) { J.q[t][k] = wide ? (uint16_t)(d[p] << 8 | d[p + 1]) : d[p]; p += wide ? 2 : 1; }
            }
        } else if (m == 0xC4) {                       // huffman tables
            for (int p = s; p + 17 <= e;) {
                int cls = d[p] >> 4, t = d[p] & 3, tot = 0;
                for (int i = 0; i < 16; i++) tot += d[p + 1 + i];
                if (cls > 1 || tot > 256 || p + 17 + tot > e) return -1;
                build(&J.h[cls][t], d + p + 1, d + p + 17);
                p += 17 + tot;
            }
        } else if (m == 0xC0 || m == 0xC1) {          // frame
            *h = d[s + 1] << 8 | d[s + 2]; *w = d[s + 3] << 8 | d[s + 4];
            J.ncomp = d[s + 5]; J.hmax = J.vmax = 1;
            if (J.ncomp != 1 && J.ncomp != 3) return -1;
            for (int i = 0; i < J.ncomp; i++) {
                J.c[i].id = d[s + 6 + i * 3]; J.c[i].h = d[s + 7 + i * 3] >> 4; J.c[i].v = d[s + 7 + i * 3] & 15; J.c[i].tq = d[s + 8 + i * 3] & 3;
                if (J.c[i].h < 1 || J.c[i].h > 2 || J.c[i].v < 1 || J.c[i].v > 2) return -1;
                if (J.c[i].h > J.hmax) J.hmax = J.c[i].h;
                if (J.c[i].v > J.vmax) J.vmax = J.c[i].v;
            }
            if (!*w || !*h || *w * *h > max_px) return -1;
        } else if (m == 0xC2 || m == 0xC3 || (m >= 0xC5 && m <= 0xCF && m != 0xC8 && m != 0xCC)) {
            return -1;                                // progressive / lossless / arithmetic
        } else if (m == 0xDD) {
            J.restart = d[s] << 8 | d[s + 1];
        } else if (m == 0xDA) {                       // scan: the image data follows
            if (!J.ncomp) return -1;
            int ns = d[s];
            for (int i = 0; i < ns; i++)
                for (int k = 0; k < J.ncomp; k++)
                    if (J.c[k].id == d[s + 1 + i * 2]) { J.c[k].td = d[s + 2 + i * 2] >> 4 & 3; J.c[k].ta = d[s + 2 + i * 2] & 3; }
            J.pos = e;
            break;
        } else if (m == 0xD9) return -1;
        J.pos = e;
    }
    if (!J.ncomp) return -1;
    int mw = J.hmax * 8, mh = J.vmax * 8, mx_n = (*w + mw - 1) / mw, my_n = (*h + mh - 1) / mh;
    J.bits = 0; J.nbits = 0;
    for (int i = 0; i < J.ncomp; i++) J.c[i].pred = 0;
    int todo = J.restart;
    for (int my = 0; my < my_n; my++)
        for (int mx = 0; mx < mx_n; mx++) {
            if (J.restart && !todo--) {               // restart marker: realign and reset predictors
                J.nbits = 0;
                while (J.pos + 1 < n && !(J.d[J.pos] == 0xFF && J.d[J.pos + 1] >= 0xD0 && J.d[J.pos + 1] <= 0xD7)) J.pos++;
                J.pos += 2;
                for (int i = 0; i < J.ncomp; i++) J.c[i].pred = 0;
                todo = J.restart - 1;
            }
            for (int i = 0; i < J.ncomp; i++)
                for (int by = 0; by < J.c[i].v; by++)
                    for (int bx = 0; bx < J.c[i].h; bx++)
                        if (block(i, bx * 8, by * 8)) return -1;
            for (int y = 0; y < mh; y++) {
                int py = my * mh + y;
                if (py >= *h) break;
                for (int x = 0; x < mw; x++) {
                    int px = mx * mw + x;
                    if (px >= *w) break;
                    int v[3];
                    for (int i = 0; i < J.ncomp; i++)
                        v[i] = J.c[i].px[(y * J.c[i].v / J.vmax) * 16 + x * J.c[i].h / J.hmax];
                    uint32_t rgb;
                    if (J.ncomp == 1) rgb = (uint32_t)v[0] * 0x010101u;
                    else {                            // ycbcr -> rgb, coefficients * 1024
                        int Y = v[0] << 10, cb = v[1] - 128, cr = v[2] - 128;
                        rgb = (uint32_t)clamp((Y + 1436 * cr) >> 10) << 16 | (uint32_t)clamp((Y - 352 * cb - 731 * cr) >> 10) << 8 | clamp((Y + 1815 * cb) >> 10);
                    }
                    out[py * *w + px] = rgb;
                }
            }
        }
    return 0;
}
