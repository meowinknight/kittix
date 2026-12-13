// fat.c - reads pictures off fat16 / fat32 partitions (the efi system partition, or any other):
// .jpg / .jpeg / .png files in the top folder, in /pictures, and in /efi/limine/pictures (where
// build.bat puts the project's pictures folder). read-only,
// long file names understood. the photos app in wm.c lists and loads them through this.
#include "kernel.h"

struct fatv {
    int disk;
    uint32_t start, bps, spc, fat, data, root_clus, root_sec, root_n, bits;   // fat/data/root_sec: in sectors of the volume
};

static uint8_t fblk[4096];
static int fblk_disk = -1;
static uint32_t fblk_no;

// sector s of the volume (bps bytes) -> its bytes, through a one-block cache
static const uint8_t* sec(const struct fatv* v, uint32_t s) {
    unsigned long long off = (unsigned long long)s * v->bps;
    uint32_t b = v->start + (uint32_t)(off / 4096);
    if (fblk_disk != v->disk || fblk_no != b) {
        if (!disk_rw(v->disk, b, fblk, 0)) { fblk_disk = -1; return 0; }
        fblk_disk = v->disk; fblk_no = b;
    }
    return fblk + off % 4096;
}

static uint32_t rd16(const uint8_t* p) { return (uint32_t)p[0] | (uint32_t)p[1] << 8; }
static uint32_t rd32(const uint8_t* p) { return rd16(p) | rd16(p + 2) << 16; }

static int fat_open(int part, struct fatv* v) {
    v->disk = parts[part].disk; v->start = parts[part].start; v->bps = 512;
    const uint8_t* b = sec(v, 0);
    if (!b || b[510] != 0x55 || b[511] != 0xAA) return 0;
    uint32_t bps = rd16(b + 11), spc = b[13], res = rd16(b + 14), nf = b[16], rootent = rd16(b + 17);
    uint32_t tot = rd16(b + 19) ? rd16(b + 19) : rd32(b + 32), fsz = rd16(b + 22) ? rd16(b + 22) : rd32(b + 36);
    if ((bps != 512 && bps != 4096) || !spc || (spc & (spc - 1)) || !res || !nf || !fsz || !tot) return 0;
    v->bps = bps; v->spc = spc; v->fat = res;
    v->root_sec = res + nf * fsz;
    v->root_n = (rootent * 32 + bps - 1) / bps;
    v->data = v->root_sec + v->root_n;
    uint32_t clusters = (tot - v->data) / spc;
    if (clusters < 4085) return 0;                    // fat12: floppies, not worth it
    v->bits = clusters < 65525 ? 16 : 32;
    v->root_clus = v->bits == 32 ? rd32(b + 44) : 0;
    return 1;
}

static uint32_t fat_next(const struct fatv* v, uint32_t c) {
    uint32_t off = c * (v->bits / 8);
    const uint8_t* p = sec(v, v->fat + off / v->bps);
    if (!p) return 0x0FFFFFFF;
    p += off % v->bps;
    uint32_t n = v->bits == 32 ? rd32(p) & 0x0FFFFFFF : rd16(p);
    return v->bits == 16 && n >= 0xFFF8 ? 0x0FFFFFFF : n;
}
static int clus_end(uint32_t c) { return c < 2 || c >= 0x0FFFFFF8; }

static int pic_ext(const char* n) {
    int l = (int)strlen(n);
    const char* e = l > 4 && n[l - 4] == '.' ? n + l - 3 : l > 5 && n[l - 5] == '.' ? n + l - 4 : "";
    char x[5] = { 0 };
    for (int i = 0; i < 4 && e[i]; i++) x[i] = (char)(e[i] | 32);
    return !strcmp(x, "jpg") || !strcmp(x, "jpeg") || !strcmp(x, "png");
}

// walks one directory (clus 0 = fat16's fixed root), adding pictures to out (if given); *sub gets the folder called want
static void scan_dir(const struct fatv* v, int part, uint32_t clus, struct Pic* out, int max, int* n, uint32_t* sub, const char* want) {
    char lfn[64]; int have_lfn = 0;
    uint32_t s = 0, c = clus, left = clus ? 0 : v->root_n;
    for (int guard = 0; guard < 4096; guard++) {      // at most 4096 sectors of directory
        uint32_t sn;
        if (!clus) { if (!left--) return; sn = v->root_sec + s++; }
        else {
            if (s == v->spc) { s = 0; c = fat_next(v, c); if (clus_end(c)) return; }
            sn = v->data + (c - 2) * v->spc + s++;
        }
        for (uint32_t o = 0; o < v->bps; o += 32) {
            const uint8_t* e = sec(v, sn);
            if (!e) return;
            e += o;
            if (e[0] == 0) return;                    // end of the directory
            if (e[0] == 0xE5) { have_lfn = 0; continue; }
            if (e[11] == 0x0F) {                      // a piece of a long name: 13 utf-16 chars, last piece first
                int seq = (e[0] & 0x1F) - 1;
                if (e[0] & 0x40) { memset(lfn, 0, sizeof lfn); have_lfn = 1; }
                static const int at[13] = { 1, 3, 5, 7, 9, 14, 16, 18, 20, 22, 24, 28, 30 };
                for (int k = 0; k < 13; k++) {
                    int i = seq * 13 + k, ch = e[at[k]] | e[at[k] + 1] << 8;
                    if (i < 63 && ch && ch != 0xFFFF) lfn[i] = ch < 128 ? (char)ch : '_';
                }
                continue;
            }
            char name[64];
            if (have_lfn && lfn[0]) strcpy(name, lfn);
            else {                                    // 8.3: "IMG_0001JPG" -> "img_0001.jpg"
                int k = 0;
                for (int i = 0; i < 8 && e[i] != ' '; i++) name[k++] = (char)(e[i] >= 'A' && e[i] <= 'Z' ? e[i] | 32 : e[i]);
                if (e[8] != ' ') { name[k++] = '.'; for (int i = 8; i < 11 && e[i] != ' '; i++) name[k++] = (char)(e[i] >= 'A' && e[i] <= 'Z' ? e[i] | 32 : e[i]); }
                name[k] = 0;
            }
            have_lfn = 0;
            if (e[11] & 0x08) continue;               // the volume label
            uint32_t fc = rd16(e + 26) | (v->bits == 32 ? rd16(e + 20) << 16 : 0);
            if (e[11] & 0x10) {
                char low[16] = { 0 };
                for (int i = 0; i < 15 && name[i]; i++) low[i] = (char)(name[i] | 32);
                if (sub && want && !strcmp(low, want)) *sub = fc;
                continue;
            }
            if (out && *n < max && pic_ext(name) && rd32(e + 28)) {
                struct Pic* p = &out[(*n)++];
                strcpy(p->name, name); p->part = part; p->clus = fc; p->size = rd32(e + 28);
            }
        }
    }
}

int pics_find(struct Pic* out, int max) {
    int n = 0;
    for (int i = 0; i < part_count; i++) {
        struct fatv v;
        if (!fat_open(i, &v)) continue;
        uint32_t sub = 0, efi = 0, lim = 0, lp = 0;
        scan_dir(&v, i, v.root_clus, out, max, &n, &sub, "pictures");
        if (sub) scan_dir(&v, i, sub, out, max, &n, 0, 0);
        scan_dir(&v, i, v.root_clus, 0, 0, 0, &efi, "efi");
        if (efi) scan_dir(&v, i, efi, 0, 0, 0, &lim, "limine");
        if (lim) scan_dir(&v, i, lim, 0, 0, 0, &lp, "pictures");
        if (lp) scan_dir(&v, i, lp, out, max, &n, 0, 0);
    }
    return n;
}

int pic_read(const struct Pic* p, uint8_t* buf, uint32_t max) {
    struct fatv v;
    if (p->part >= part_count || !fat_open(p->part, &v) || p->size > max) return -1;
    uint32_t got = 0, c = p->clus;
    while (got < p->size) {
        if (clus_end(c)) return -1;
        for (uint32_t s = 0; s < v.spc && got < p->size; s++) {
            const uint8_t* d = sec(&v, v.data + (c - 2) * v.spc + s);
            if (!d) return -1;
            uint32_t k = p->size - got < v.bps ? p->size - got : v.bps;
            memcpy(buf + got, d, k);
            got += k;
        }
        c = fat_next(&v, c);
    }
    return (int)got;
}
