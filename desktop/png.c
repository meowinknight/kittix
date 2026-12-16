// png decoder for the web browser: zlib inflate (stored, fixed and dynamic huffman blocks), all five
// colour types, bit depths 1-16, palettes with transparency, adam7 interlacing. transparent pixels are
// blended onto white (the page colour). no checksums are checked: a broken file just looks broken.
#include <stdint.h>
#include "png.h"

// ---- input: the zlib stream, spread over the file's IDAT chunks
static struct { const uint8_t* d; int n, pos, left; uint32_t bits; int nb; int bad; } in;

static int next_byte(void) {
    while (in.left == 0) {                            // this IDAT is used up: find the next one
        if (in.pos + 12 > in.n) { in.bad = 1; return 0; }
        int len = (int)((uint32_t)in.d[in.pos] << 24 | in.d[in.pos + 1] << 16 | in.d[in.pos + 2] << 8 | in.d[in.pos + 3]);
        const uint8_t* t = in.d + in.pos + 4;
        in.pos += 8;
        if (t[0] == 'I' && t[1] == 'D' && t[2] == 'A' && t[3] == 'T') { in.left = len; if (len < 0 || in.pos + len > in.n) { in.bad = 1; return 0; } }
        else { in.pos += len + 4; if (len < 0 || in.pos > in.n) { in.bad = 1; return 0; } continue; }
        if (!len) { in.pos += 4; continue; }
    }
    int b = in.d[in.pos++];
    if (--in.left == 0) in.pos += 4;                  // skip the chunk's crc
    return b;
}
static int bits(int k) {
    while (in.nb < k) { in.bits |= (uint32_t)next_byte() << in.nb; in.nb += 8; }
    int v = (int)(in.bits & ((1u << k) - 1));
    in.bits >>= k; in.nb -= k;
    return v;
}

// ---- huffman tables (canonical codes, decoded a bit at a time)
struct huff { uint16_t count[16], sym[320]; };

static int build(struct huff* h, const uint8_t* len, int n) {
    uint16_t offs[16];
    for (int i = 0; i < 16; i++) h->count[i] = 0;
    for (int i = 0; i < n; i++) h->count[len[i]]++;
    h->count[0] = 0;
    offs[1] = 0;
    for (int i = 1; i < 15; i++) offs[i + 1] = (uint16_t)(offs[i] + h->count[i]);
    for (int i = 0; i < n; i++) if (len[i]) h->sym[offs[len[i]]++] = (uint16_t)i;
    return 0;
}
static int decode(const struct huff* h) {
    int code = 0, first = 0, index = 0;
    for (int l = 1; l < 16; l++) {
        code |= bits(1);
        int c = h->count[l];
        if (code - c < first) return h->sym[index + (code - first)];
        index += c; first += c; first <<= 1; code <<= 1;
    }
    return -1;
}

static const uint16_t len_base[29] = { 3, 4, 5, 6, 7, 8, 9, 10, 11, 13, 15, 17, 19, 23, 27, 31, 35, 43, 51, 59, 67, 83, 99, 115, 131, 163, 195, 227, 258 };
static const uint8_t len_extra[29] = { 0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2, 2, 3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 0 };
static const uint16_t dist_base[30] = { 1, 2, 3, 4, 5, 7, 9, 13, 17, 25, 33, 49, 65, 97, 129, 193, 257, 385, 513, 769, 1025, 1537, 2049, 3073, 4097, 6145, 8193, 12289, 16385, 24577 };
static const uint8_t dist_extra[30] = { 0, 0, 0, 0, 1, 1, 2, 2, 3, 3, 4, 4, 5, 5, 6, 6, 7, 7, 8, 8, 9, 9, 10, 10, 11, 11, 12, 12, 13, 13 };

// inflates the zlib stream into out (max bytes). returns bytes written, -1 = broken
static int inflate(uint8_t* out, int max) {
    static struct huff lit, dist;
    int o = 0, last;
    bits(16);                                         // zlib header
    do {
        last = bits(1);
        int type = bits(2);
        if (type == 0) {                              // stored
            in.bits = 0; in.nb = 0;                   // to a byte boundary
            int len = next_byte() | next_byte() << 8;
            next_byte(); next_byte();
            while (len-- > 0 && o < max) out[o++] = (uint8_t)next_byte();
        } else if (type == 1 || type == 2) {
            uint8_t lens[320];
            if (type == 1) {                          // fixed codes
                int i = 0;
                for (; i < 144; i++) lens[i] = 8;
                for (; i < 256; i++) lens[i] = 9;
                for (; i < 280; i++) lens[i] = 7;
                for (; i < 288; i++) lens[i] = 8;
                build(&lit, lens, 288);
                for (i = 0; i < 30; i++) lens[i] = 5;
                build(&dist, lens, 30);
            } else {                                  // dynamic codes, described by a code-length code
                static const uint8_t order[19] = { 16, 17, 18, 0, 8, 7, 9, 6, 10, 5, 11, 4, 12, 3, 13, 2, 14, 1, 15 };
                int nlen = bits(5) + 257, ndist = bits(5) + 1, ncode = bits(4) + 4;
                if (nlen > 286 || ndist > 30) return -1;
                uint8_t cl[19] = { 0 };
                for (int i = 0; i < ncode; i++) cl[order[i]] = (uint8_t)bits(3);
                struct huff clh;
                build(&clh, cl, 19);
                for (int i = 0; i < nlen + ndist;) {
                    int sym = decode(&clh);
                    if (sym < 0) return -1;
                    if (sym < 16) { lens[i++] = (uint8_t)sym; continue; }
                    int rep, val = 0;
                    if (sym == 16) { if (!i) return -1; val = lens[i - 1]; rep = 3 + bits(2); }
                    else if (sym == 17) rep = 3 + bits(3);
                    else rep = 11 + bits(7);
                    if (i + rep > nlen + ndist) return -1;
                    while (rep--) lens[i++] = (uint8_t)val;
                }
                build(&lit, lens, nlen);
                build(&dist, lens + nlen, ndist);
            }
            for (;;) {
                int sym = decode(&lit);
                if (sym < 0 || in.bad) return -1;
                if (sym < 256) { if (o < max) out[o++] = (uint8_t)sym; continue; }
                if (sym == 256) break;
                sym -= 257;
                if (sym >= 29) return -1;
                int len = len_base[sym] + bits(len_extra[sym]);
                int ds = decode(&dist);
                if (ds < 0 || ds >= 30) return -1;
                int back = dist_base[ds] + bits(dist_extra[ds]);
                if (back > o) return -1;
                while (len-- > 0 && o < max) { out[o] = out[o - back]; o++; }
            }
        } else return -1;
        if (in.bad) return -1;
    } while (!last);
    return o;
}

static int paeth(int a, int b, int c) {
    int p = a + b - c, pa = p > a ? p - a : a - p, pb = p > b ? p - b : b - p, pc = p > c ? p - c : c - p;
    return pa <= pb && pa <= pc ? a : pb <= pc ? b : c;
}

int png_decode(const uint8_t* d, int n, uint32_t* out, int room, int* w, int* h) {
    static const uint8_t sig[8] = { 137, 'P', 'N', 'G', 13, 10, 26, 10 };
    *w = *h = 0;
    if (n < 33) return -1;
    for (int i = 0; i < 8; i++) if (d[i] != sig[i]) return -1;
    if (d[12] != 'I' || d[13] != 'H' || d[14] != 'D' || d[15] != 'R') return -1;
    int W = (int)((uint32_t)d[16] << 24 | d[17] << 16 | d[18] << 8 | d[19]);
    int H = (int)((uint32_t)d[20] << 24 | d[21] << 16 | d[22] << 8 | d[23]);
    int depth = d[24], ct = d[25], lace = d[28];
    int ch = ct == 0 ? 1 : ct == 2 ? 3 : ct == 3 ? 1 : ct == 4 ? 2 : ct == 6 ? 4 : 0;
    if (!ch || W <= 0 || H <= 0 || W > 16384 || H > 16384 || (depth != 1 && depth != 2 && depth != 4 && depth != 8 && depth != 16)) return -1;
    int bpp = ch * depth, bypp = bpp >= 8 ? bpp / 8 : 1;
    // memory: the pixels, then the inflated rows (worst case: every adam7 pass adds a filter byte per row)
    int stride_max = (W * bpp + 7) / 8;               // at most 16384 * 64 bits: fits an int
    long long need_px = (long long)W * H * 4, raw_max = (long long)H * (1 + stride_max) + 7LL * H + 64;
    if (need_px + raw_max > room) return -1;
    uint8_t* raw = (uint8_t*)out + need_px;

    // palette, transparency
    uint32_t pal[256]; uint8_t pal_a[256];
    int key = -1, key_r = -1, key_g = -1, key_b = -1;
    for (int i = 0; i < 256; i++) { pal[i] = 0; pal_a[i] = 255; }
    int first_idat = -1;
    for (int p = 8; p + 12 <= n;) {
        int len = (int)((uint32_t)d[p] << 24 | d[p + 1] << 16 | d[p + 2] << 8 | d[p + 3]);
        const uint8_t* t = d + p + 4, *c = d + p + 8;
        if (len < 0 || p + 12 + len > n) break;
        if (t[0] == 'P' && t[1] == 'L' && t[2] == 'T' && t[3] == 'E')
            for (int i = 0; i < len / 3 && i < 256; i++) pal[i] = (uint32_t)c[i * 3] << 16 | c[i * 3 + 1] << 8 | c[i * 3 + 2];
        if (t[0] == 't' && t[1] == 'R' && t[2] == 'N' && t[3] == 'S') {
            if (ct == 3) for (int i = 0; i < len && i < 256; i++) pal_a[i] = c[i];
            else if (ct == 0 && len >= 2) key = c[0] << 8 | c[1];
            else if (ct == 2 && len >= 6) { key_r = c[0] << 8 | c[1]; key_g = c[2] << 8 | c[3]; key_b = c[4] << 8 | c[5]; }
        }
        if (t[0] == 'I' && t[1] == 'D' && t[2] == 'A' && t[3] == 'T' && first_idat < 0) first_idat = p;
        if (t[0] == 'I' && t[1] == 'E' && t[2] == 'N' && t[3] == 'D') break;
        p += 12 + len;
    }
    if (first_idat < 0) return -1;
    in.d = d; in.n = n; in.pos = first_idat; in.left = 0; in.bits = 0; in.nb = 0; in.bad = 0;
    int got = inflate(raw, (int)raw_max);
    if (got <= 0) return -1;

    // the passes: one for a plain image, seven for adam7 (start x, y, step x, y)
    static const uint8_t a7[7][4] = { { 0, 0, 8, 8 }, { 4, 0, 8, 8 }, { 0, 4, 4, 8 }, { 2, 0, 4, 4 }, { 0, 2, 2, 4 }, { 1, 0, 2, 2 }, { 0, 1, 1, 2 } };
    static const uint8_t one[1][4] = { { 0, 0, 1, 1 } };
    const uint8_t (*pass)[4] = lace ? a7 : one;
    int npass = lace ? 7 : 1, at = 0, maxv = (1 << depth) - 1;
    for (int ps = 0; ps < npass; ps++) {
        int x0 = pass[ps][0], y0 = pass[ps][1], dx = pass[ps][2], dy = pass[ps][3];
        int pw = (W - x0 + dx - 1) / dx, ph = (H - y0 + dy - 1) / dy;
        if (pw <= 0 || ph <= 0) continue;
        int stride = (pw * bpp + 7) / 8;
        uint8_t* prev = 0;
        for (int y = 0; y < ph; y++) {
            if (at + 1 + stride > got) return -1;
            int f = raw[at];
            uint8_t* row = raw + at + 1;
            for (int i = 0; i < stride; i++) {        // undo the row filter
                int a = i >= bypp ? row[i - bypp] : 0, b = prev ? prev[i] : 0, c = (prev && i >= bypp) ? prev[i - bypp] : 0;
                int v = row[i];
                if (f == 1) v += a; else if (f == 2) v += b; else if (f == 3) v += (a + b) / 2; else if (f == 4) v += paeth(a, b, c);
                row[i] = (uint8_t)v;
            }
            for (int x = 0; x < pw; x++) {            // to rgb, blended onto white
                int s[4];
                for (int k = 0; k < ch; k++) {
                    int bit = (x * ch + k) * depth;
                    if (depth == 16) s[k] = row[bit / 8] << 8 | row[bit / 8 + 1];
                    else if (depth == 8) s[k] = row[bit / 8];
                    else s[k] = (row[bit / 8] >> (8 - depth - bit % 8)) & maxv;
                }
                int r, g, b, al = 255;
                if (ct == 3) { uint32_t c = pal[s[0] & 255]; r = c >> 16; g = (c >> 8) & 255; b = c & 255; al = pal_a[s[0] & 255]; }
                else {
                    int sc = depth == 16 ? 257 : 255 / maxv;   // to 0..255 (16-bit: divide)
                    if (ct == 0 || ct == 4) {
                        if (ct == 0 && s[0] == key) al = 0;
                        r = g = b = depth == 16 ? s[0] / sc : s[0] * sc;
                        if (ct == 4) al = depth == 16 ? s[1] / sc : s[1];
                    } else {
                        if (ct == 2 && s[0] == key_r && s[1] == key_g && s[2] == key_b) al = 0;
                        r = depth == 16 ? s[0] / sc : s[0]; g = depth == 16 ? s[1] / sc : s[1]; b = depth == 16 ? s[2] / sc : s[2];
                        if (ct == 6) al = depth == 16 ? s[3] / sc : s[3];
                    }
                }
                if (al < 255) { r = (r * al + 255 * (255 - al)) / 255; g = (g * al + 255 * (255 - al)) / 255; b = (b * al + 255 * (255 - al)) / 255; }
                out[(y0 + y * dy) * W + x0 + x * dx] = (uint32_t)r << 16 | (uint32_t)g << 8 | (uint32_t)b;
            }
            prev = row;
            at += 1 + stride;
        }
    }
    *w = W; *h = H;
    return 0;
}
