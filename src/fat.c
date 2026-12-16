// fat.c - reads pictures off fat16 / fat32 partitions (the efi system partition, or any other):
// .jpg / .jpeg / .png files in the top folder, in /pictures, and in /efi/limine/pictures (where
// build.bat puts the project's pictures folder). read-only,
// long file names understood. the desktop's photos app lists and loads them through this.
// fat_replace (the system update) is the one writer: it swaps one file's contents for new ones.
#include "kernel.h"

struct fatv {
    int disk;
    uint32_t start, bps, spc, fat, data, root_clus, root_sec, root_n, bits, nf, fsz, clusters, fsinfo;   // fat/data/root_sec: in sectors of the volume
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
    v->bps = bps; v->spc = spc; v->fat = res; v->nf = nf; v->fsz = fsz;
    v->root_sec = res + nf * fsz;
    v->root_n = (rootent * 32 + bps - 1) / bps;
    v->data = v->root_sec + v->root_n;
    uint32_t clusters = (tot - v->data) / spc;
    if (clusters < 4085) return 0;                    // fat12: floppies, not worth it
    v->bits = clusters < 65525 ? 16 : 32;
    v->clusters = clusters;
    v->fsinfo = v->bits == 32 ? rd16(b + 48) : 0;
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
static uint32_t ent_sn, ent_off, ent_size;          // where scan_dir found `want`
static int want_files;                                // fat_find: `want` may be a file too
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
            char low[16] = { 0 };
            for (int i = 0; i < 15 && name[i]; i++) low[i] = (char)(name[i] | 32);
            if (sub && want && !strcmp(low, want) && (want_files || (e[11] & 0x10))) { *sub = fc; ent_sn = sn; ent_off = o; ent_size = rd32(e + 28); }
            if (e[11] & 0x10) continue;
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

// ---- writing (the system update)
// puts n bytes at byte `at` of volume sector s, writing its whole 4 kb block back
static int sec_put(const struct fatv* v, uint32_t s, uint32_t at, const void* src, uint32_t n) {
    uint8_t* p = (uint8_t*)sec(v, s);
    if (!p) return 0;
    memcpy(p + at, src, n);
    if (!disk_rw(v->disk, fblk_no, fblk, 1)) { fblk_disk = -1; return 0; }
    return 1;
}
static int fat_set(const struct fatv* v, uint32_t c, uint32_t val) {     // in every copy of the fat
    uint32_t w = v->bits / 8, off = c * w;
    for (uint32_t k = 0; k < v->nf; k++) {
        uint32_t s = v->fat + k * v->fsz + off / v->bps;
        const uint8_t* p = sec(v, s);
        if (!p) return 0;
        uint32_t x = w == 4 ? (rd32(p + off % v->bps) & 0xF0000000u) | (val & 0x0FFFFFFF) : val & 0xFFFF;
        uint8_t b[4] = { (uint8_t)x, (uint8_t)(x >> 8), (uint8_t)(x >> 16), (uint8_t)(x >> 24) };
        if (!sec_put(v, s, off % v->bps, b, w)) return 0;
    }
    return 1;
}
static uint32_t raw_next(const struct fatv* v, uint32_t c) {             // 0 = free
    uint32_t off = c * (v->bits / 8);
    const uint8_t* p = sec(v, v->fat + off / v->bps);
    return !p ? 1 : v->bits == 32 ? rd32(p + off % v->bps) & 0x0FFFFFFF : rd16(p + off % v->bps);
}

// finds folder/folder/file (lower case) on fat partition part: 1 = there, *pic set to read it with pic_read
int fat_find(int part, const char* path, struct Pic* pic) {
    struct fatv v;
    if (part >= part_count || !fat_open(part, &v)) return 0;
    uint32_t dir = v.root_clus;
    char want[16];
    for (const char* p = path; ; ) {
        int k = 0;
        while (*p && *p != '/' && k < 15) want[k++] = *p++;
        want[k] = 0;
        uint32_t found = 0xFFFFFFFF;
        want_files = !*p;
        scan_dir(&v, part, dir, 0, 0, 0, &found, want);
        want_files = 0;
        if (found == 0xFFFFFFFF) return 0;
        if (!*p) { strcpy(pic->name, want); pic->part = part; pic->clus = found; pic->size = ent_size; return 1; }
        dir = found; p++;
    }
}

// makes the file at path (fat_find's form) hold data instead. the new contents go into free clusters
// first and are read back and checked; only then does the file's 32-byte entry switch to them (one
// sector write), and the old clusters are freed. a power cut before the switch leaves the old file
// whole; after it, the new one (at worst, unfreed clusters that chkdsk gives back). 0 = failed, err set
int fat_replace(int part, const char* path, const uint8_t* data, uint32_t len, const char** err) {
    struct fatv v;
    struct Pic old;
    *err = "the file isn't there";
    if (!fat_find(part, path, &old) || !fat_open(part, &v)) return 0;
    uint32_t sn = ent_sn, so = ent_off, cb = v.bps * v.spc;
    uint32_t need = (len + cb - 1) / cb, first = 0, prev = 0, hint = 2, got = 0;
    if (!need) need = 1;
    *err = "the disk couldn't be written";
    for (uint32_t i = 0; i < need; i++) {
        while (hint < v.clusters + 2 && raw_next(&v, hint)) hint++;
        if (hint >= v.clusters + 2) { *err = "the partition is full"; goto undo; }
        uint32_t c = hint++;
        if (!fat_set(&v, c, 0x0FFFFFFF) || (prev && !fat_set(&v, prev, c))) goto undo;
        if (!prev) first = c;
        prev = c; got++;
        for (uint32_t s = 0; s < v.spc; s++) {
            uint32_t at = i * cb + s * v.bps, n = at < len ? (len - at < v.bps ? len - at : v.bps) : 0;
            static uint8_t pad[4096];
            memset(pad, 0, v.bps);
            if (n) memcpy(pad, data + at, n);
            if (!sec_put(&v, v.data + (c - 2) * v.spc + s, 0, pad, v.bps)) goto undo;
        }
    }
    {   // read it back before switching
        struct Pic nw = old;
        nw.clus = first; nw.size = len;
        uint8_t* chk = (uint8_t*)kmalloc(len + 1);
        if (!chk) { *err = "not enough memory to check the copy"; goto undo; }
        int same = pic_read(&nw, chk, len) == (int)len && !memcmp(chk, data, len);
        kfree(chk);
        if (!same) { *err = "the copy read back wrong"; goto undo; }
    }
    uint8_t e[32];
    const uint8_t* ep = sec(&v, sn);
    if (!ep) goto undo;
    memcpy(e, ep + so, 32);
    e[20] = (uint8_t)(first >> 16); e[21] = (uint8_t)(first >> 24);
    e[26] = (uint8_t)first; e[27] = (uint8_t)(first >> 8);
    e[28] = (uint8_t)len; e[29] = (uint8_t)(len >> 8); e[30] = (uint8_t)(len >> 16); e[31] = (uint8_t)(len >> 24);
    if (!sec_put(&v, sn, so, e, 32)) goto undo;
    for (uint32_t c = old.clus, guard = 0; !clus_end(c) && guard < v.clusters; guard++) {   // free the old ones
        uint32_t n = fat_next(&v, c);
        fat_set(&v, c, 0);
        c = n;
    }
    if (v.fsinfo) { uint8_t u[4] = { 0xFF, 0xFF, 0xFF, 0xFF }; sec_put(&v, v.fsinfo, 488, u, 4); }   // free count: unknown
    disk_flush(v.disk);
    return 1;
undo:                                                 // give back what was taken; the old file is untouched
    for (uint32_t c = first, k = 0; c && k < got; k++) { uint32_t n = k + 1 < got ? fat_next(&v, c) : 0; fat_set(&v, c, 0); c = n; }
    disk_flush(v.disk);
    return 0;
}
