// git: version control for kittix. repositories are real git repositories (objects in one pack file with its index,
// .git/index, refs), so a folder copied to another computer works with the git there.
//
// shortcut: no push, pull or merge, one pack of at most 4 mb, files up to 2 mb, and names kittix can't hold
// (over 31 letters) are left out of the folder; push needs a way to keep a token safely first.
#include "kittix.h"

typedef unsigned char u8;
typedef unsigned u32;
enum { OBJ_MAX = 2 << 20, PACK_MAX = 4 << 20, OBJS = 16000, ENTS = 3000, PATH = 96 };
enum { T_COMMIT = 1, T_TREE = 2, T_BLOB = 3, T_OFS = 6, T_REF = 7 };
static const char* const type_name[] = { "", "commit", "tree", "blob", "tag" };

static u8 pk[2 * PACK_MAX];                           // the pack. a download needs all of it, else the top half is scratch:
#define scratch (pk + PACK_MAX)                       // an older object while deltas are put together, and
#define delta (pk + PACK_MAX + OBJ_MAX)               // the delta
static u8 buf_a[OBJ_MAX], file[OBJ_MAX];              // a whole object; a file of the folder
static int pkn;                                       // bytes of the pack so far, without its checksum
struct obj { u8 sha[20]; u32 off, crc; };
static struct obj objs[OBJS];
static int nobjs, pack_new;
struct ent { char path[PATH]; u8 sha[20]; u32 mode; };
static struct ent idx[ENTS], head[ENTS], work[ENTS];  // what the next commit has, the last one has, the folder has
static int nidx, nhead, nwork;
static char root[PATH], cwd[256], branch[64];

// the compiler calls these for structs it copies or clears
void* memcpy(void* to, const void* from, unsigned n) { u8* t = to; const u8* f = from; while (n--) *t++ = *f++; return to; }
void* memset(void* to, int v, unsigned n) { u8* t = to; while (n--) *t++ = (u8)v; return to; }

// ---- small helpers
static void put(const char* a, const char* b, const char* c) { print(a); if (b) print(b); if (c) print(c); }
static void die(const char* a, const char* b) { put("git: ", a, b); print("\n"); exit(1); }
static int cmp(const void* a, const void* b, int n) {
    const u8 *x = a, *y = b;
    for (int i = 0; i < n; i++) if (x[i] != y[i]) return x[i] - y[i];
    return 0;
}
static int starts(const char* s, const char* with) { while (*with) if (*s++ != *with++) return 0; return 1; }
static void copy(void* to, const void* from, int n) { u8* t = to; const u8* f = from; while (n-- > 0) *t++ = *f++; }   // also onto itself, further down
static void cat(char* to, int max, const char* s) { int n = strlen(to); while (*s && n < max - 1) to[n++] = *s++; to[n] = 0; if (*s) die("too long: ", to); }
static const char* at(const char* path) {             // where a file of the repository is
    static char b[2][256]; static int k;
    char* t = b[k ^= 1];
    t[0] = 0; cat(t, 256, root); cat(t, 256, "/"); cat(t, 256, path);
    return t;
}
static void hex(const u8* s, char* t) { for (int i = 0; i < 20; i++) { t[2 * i] = "0123456789abcdef"[s[i] >> 4]; t[2 * i + 1] = "0123456789abcdef"[s[i] & 15]; } t[40] = 0; }
static int unhex(const char* t, u8* s) {              // 0 = those are not 40 hex digits
    for (int i = 0; i < 40; i++) {
        int c = t[i], v = c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : -1;
        if (v < 0) return 0;
        s[i / 2] = (u8)(i & 1 ? s[i / 2] | v : v << 4);
    }
    return 1;
}
static u32 be32(const u8* p) { return (u32)p[0] << 24 | (u32)p[1] << 16 | (u32)p[2] << 8 | p[3]; }
static void w32(u8* p, u32 v) { p[0] = (u8)(v >> 24); p[1] = (u8)(v >> 16); p[2] = (u8)(v >> 8); p[3] = (u8)v; }

// ---- checksums: sha-1, crc-32
struct sha { u32 h[5]; u8 b[64]; u32 n; };
static u32 rol(u32 x, int k) { return x << k | x >> (32 - k); }
static void sha_block(struct sha* s) {
    u32 w[80], a = s->h[0], b = s->h[1], c = s->h[2], d = s->h[3], e = s->h[4];
    for (int i = 0; i < 16; i++) w[i] = be32(s->b + 4 * i);
    for (int i = 16; i < 80; i++) w[i] = rol(w[i - 3] ^ w[i - 8] ^ w[i - 14] ^ w[i - 16], 1);
    for (int i = 0; i < 80; i++) {
        u32 f = i < 20 ? ((b & c) | (~b & d)) + 0x5A827999 : i < 40 ? (b ^ c ^ d) + 0x6ED9EBA1 :
                i < 60 ? ((b & c) | (b & d) | (c & d)) + 0x8F1BBCDC : (b ^ c ^ d) + 0xCA62C1D6;
        f += rol(a, 5) + e + w[i];
        e = d; d = c; c = rol(b, 30); b = a; a = f;
    }
    s->h[0] += a; s->h[1] += b; s->h[2] += c; s->h[3] += d; s->h[4] += e;
}
static void sha_start(struct sha* s) { s->h[0] = 0x67452301; s->h[1] = 0xEFCDAB89; s->h[2] = 0x98BADCFE; s->h[3] = 0x10325476; s->h[4] = 0xC3D2E1F0; s->n = 0; }
static void sha_add(struct sha* s, const void* d, int n) { const u8* p = d; while (n-- > 0) { s->b[s->n++ & 63] = *p++; if (!(s->n & 63)) sha_block(s); } }
static void sha_end(struct sha* s, u8* out) {
    u32 n = s->n; u8 len[8] = { 0 };
    w32(len + 4, n << 3); len[3] = (u8)(n >> 29);
    sha_add(s, "\x80", 1);
    while ((s->n & 63) != 56) sha_add(s, "", 1);
    sha_add(s, len, 8);
    for (int i = 0; i < 5; i++) w32(out + 4 * i, s->h[i]);
}
static void num(char* t, u32 v) { char r[12]; int n = 0, k = 0; do { r[n++] = (char)('0' + v % 10); v /= 10; } while (v); while (n) t[k++] = r[--n]; t[k] = 0; }
static void obj_name(int type, const void* d, int n, u8* out) {
    struct sha s; char h[32] = "";
    cat(h, 32, type_name[type]); cat(h, 32, " "); num(h + strlen(h), (u32)n);
    sha_start(&s); sha_add(&s, h, strlen(h) + 1); sha_add(&s, d, n); sha_end(&s, out);
}
static u32 crc(const u8* p, int n) {
    static u32 t[256];
    if (!t[1]) for (u32 i = 0; i < 256; i++) { u32 c = i; for (int k = 0; k < 8; k++) c = c & 1 ? c >> 1 ^ 0xEDB88320 : c >> 1; t[i] = c; }
    u32 c = ~0u;
    while (n-- > 0) c = c >> 8 ^ t[(c ^ *p++) & 255];
    return ~c;
}

// ---- zlib inflate, from the pack at z
static u32 zbits; static int znb, z, zbad;
static int bits(int k) {
    while (znb < k) { if (z >= pkn) { zbad = 1; return 0; } zbits |= (u32)pk[z++] << znb; znb += 8; }
    int v = (int)(zbits & ((1u << k) - 1));
    zbits >>= k; znb -= k;
    return v;
}
struct huff { unsigned short count[16], sym[320]; };
static void build(struct huff* h, const u8* len, int n) {
    int offs[17];
    for (int i = 0; i < 16; i++) h->count[i] = 0;
    for (int i = 0; i < n; i++) h->count[len[i]]++;
    h->count[0] = 0; offs[1] = 0;
    for (int i = 1; i < 16; i++) offs[i + 1] = offs[i] + h->count[i];
    for (int i = 0; i < n; i++) if (len[i]) h->sym[offs[len[i]]++] = (unsigned short)i;
}
static int decode(const struct huff* h) {
    int code = 0, first = 0, index = 0;
    for (int l = 1; l < 16 && !zbad; l++) {
        code |= bits(1);
        int c = h->count[l];
        if (code - c < first) return h->sym[index + (code - first)];
        index += c; first += c; first <<= 1; code <<= 1;
    }
    return -1;
}
static int inflate(int from, u8* out, int max) {      // -> bytes, -1 = broken or more than max. z: where the stream ended
    static const unsigned short lbase[29] = { 3, 4, 5, 6, 7, 8, 9, 10, 11, 13, 15, 17, 19, 23, 27, 31, 35, 43, 51, 59, 67, 83, 99, 115, 131, 163, 195, 227, 258 };
    static const u8 lext[29] = { 0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2, 2, 3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 0 };
    static const unsigned short dbase[30] = { 1, 2, 3, 4, 5, 7, 9, 13, 17, 25, 33, 49, 65, 97, 129, 193, 257, 385, 513, 769, 1025, 1537, 2049, 3073, 4097, 6145, 8193, 12289, 16385, 24577 };
    static const u8 order[19] = { 16, 17, 18, 0, 8, 7, 9, 6, 10, 5, 11, 4, 12, 3, 13, 2, 14, 1, 15 };
    static struct huff lit, dist, clh;
    int o = 0, last;
    z = from; zbits = 0; znb = zbad = 0;
    bits(16);
    do {
        last = bits(1);
        int type = bits(2);
        if (type == 0) {
            zbits = 0; znb = 0;
            int len = bits(16); bits(16);
            if (zbad || len > max - o || len > pkn - z) return -1;
            copy(out + o, pk + z, len); o += len; z += len;
            continue;
        }
        if (type == 3) return -1;
        u8 lens[320];
        if (type == 1) {
            for (int i = 0; i < 288; i++) lens[i] = i < 144 ? 8 : i < 256 ? 9 : i < 280 ? 7 : 8;
            build(&lit, lens, 288);
            for (int i = 0; i < 30; i++) lens[i] = 5;
            build(&dist, lens, 30);
        } else {
            int nlen = bits(5) + 257, nd = bits(5) + 1, nc = bits(4) + 4;
            u8 cl[19] = { 0 };
            if (nlen > 286 || nd > 30) return -1;
            for (int i = 0; i < nc; i++) cl[order[i]] = (u8)bits(3);
            build(&clh, cl, 19);
            for (int i = 0; i < nlen + nd;) {
                int s = decode(&clh), rep = 1, val = s;
                if (s < 0 || (s == 16 && !i)) return -1;
                if (s == 16) { val = lens[i - 1]; rep = 3 + bits(2); }
                if (s == 17) { val = 0; rep = 3 + bits(3); }
                if (s == 18) { val = 0; rep = 11 + bits(7); }
                if (i + rep > nlen + nd) return -1;
                while (rep--) lens[i++] = (u8)val;
            }
            build(&lit, lens, nlen); build(&dist, lens + nlen, nd);
        }
        for (;;) {
            int s = decode(&lit);
            if (s < 0 || zbad || s > 285) return -1;
            if (s == 256) break;
            if (s < 256) { if (o >= max) return -1; out[o++] = (u8)s; continue; }
            int len = lbase[s - 257] + bits(lext[s - 257]), d = decode(&dist);
            if (d < 0 || d > 29) return -1;
            int back = dbase[d] + bits(d < 2 ? 0 : d / 2 - 1);
            if (back > o || len > max - o) return -1;
            while (len--) { out[o] = out[o - back]; o++; }
        }
    } while (!last && !zbad);
    if (zbad) return -1;
    z += 4;                                           // its adler-32: the pack and every object have a sha-1 anyway
    return o;
}

// ---- the pack
static int find(const u8* sha) { for (int i = 0; i < nobjs; i++) if (objs[i].sha[0] == sha[0] && !cmp(objs[i].sha, sha, 20)) return i; return -1; }
static int obj_head(int* o, int* type) {              // the size; *o goes to what follows
    int c = pk[(*o)++], sh = 4; u32 n = c & 15;
    *type = c >> 4 & 7;
    while (c & 128 && *o < pkn) { c = pk[(*o)++]; if (sh < 32) n |= (u32)(c & 127) << sh; sh += 7; }
    return (int)n;
}
static int ofs_base(int* o, int off) {                // an ofs-delta's base. *o: after it. -1 = broken
    int c = pk[(*o)++]; u32 d = c & 127;
    while (c & 128 && *o < pkn) { c = pk[(*o)++]; d = (d + 1) << 7 | (c & 127); }
    return d == 0 || d > (u32)off ? -1 : off - (int)d;
}
static u32 dsize(const u8** d, const u8* e) {
    u32 v = 0; int sh = 0, c;
    do { if (*d >= e) return 0; c = *(*d)++; if (sh < 32) v |= (u32)(c & 127) << sh; sh += 7; } while (c & 128);
    return v;
}
static int patch(const u8* base, int bn, const u8* d, int dn, u8* out) {   // base + delta -> bytes, -1 = broken
    const u8* e = d + dn; int o = 0;
    if (dsize(&d, e) != (u32)bn) return -1;
    u32 want = dsize(&d, e);
    if (want > OBJ_MAX) return -1;
    while (d < e) {
        int c = *d++;
        if (c & 128) {
            u32 from = 0, n = 0;
            for (int i = 0; i < 4; i++) if (c >> i & 1) { if (d >= e) return -1; from |= (u32)*d++ << 8 * i; }
            for (int i = 0; i < 3; i++) if (c >> (4 + i) & 1) { if (d >= e) return -1; n |= (u32)*d++ << 8 * i; }
            if (!n) n = 0x10000;
            if (from > (u32)bn || n > (u32)bn - from || n > want - (u32)o) return -1;
            copy(out + o, base + from, (int)n); o += (int)n;
        } else {
            if (!c || c > e - d || (u32)c > want - (u32)o) return -1;
            copy(out + o, d, c); o += c; d += c;
        }
    }
    return (u32)o == want ? o : -1;
}
static u8* obj; static int obj_n, obj_type;           // the object read last
static int read_at(int off) {                         // 1 = obj is the one at off, 0 = it needs one we don't have, -1 = broken
    static int chain[4096]; int n = 0, o, type, len;
    for (;;) {
        o = off; len = obj_head(&o, &type);
        if (type != T_OFS && type != T_REF) break;
        if (n == 4096) return -1;
        if (type == T_OFS) { int b = ofs_base(&o, off); if (b < 12) return -1; chain[n++] = o; off = b; }
        else { int i = find(pk + o); if (i < 0) return 0; chain[n++] = o + 20; off = (int)objs[i].off; }
    }
    obj = buf_a; obj_type = type;
    if (type < 1 || type > 4 || len < 0 || len > OBJ_MAX || (obj_n = inflate(o, obj, OBJ_MAX)) != len) return -1;
    while (n--) {
        u8* to = obj == buf_a ? scratch : buf_a;
        int dn = inflate(chain[n], delta, OBJ_MAX);
        if (dn < 0 || (obj_n = patch(obj, obj_n, delta, dn, to)) < 0) return -1;
        obj = to;
    }
    return 1;
}
static void get(const u8* sha, int type) {            // obj = that object
    int i = find(sha); char h[41];
    hex(sha, h);
    if (i < 0) die("this repository lacks the object ", h);
    if (read_at((int)objs[i].off) != 1 || obj_type != type) die("damaged object ", h);
}
static void put_obj(int type, const void* d, int n, u8* sha) {   // keeps it in the pack
    obj_name(type, d, n, sha);
    if (find(sha) >= 0) return;
    if (nobjs == OBJS || n > PACK_MAX - pkn - n / 65535 * 5 - 64) die("the repository is full (4 mb at most)", 0);
    int start = pkn, left = n >> 4; const u8* p = d;
    u32 a = 1, b = 0;                                 // adler-32
    pk[pkn++] = (u8)(type << 4 | (n & 15) | (left ? 128 : 0));
    while (left) { pk[pkn++] = (u8)((left & 127) | (left > 127 ? 128 : 0)); left >>= 7; }
    pk[pkn++] = 0x78; pk[pkn++] = 1;
    // shortcut: not compressed (the zlib "stored" kind); add a compressor when 4 mb gets tight
    do {
        int k = n > 65535 ? 65535 : n;
        n -= k;
        pk[pkn++] = !n; pk[pkn++] = (u8)k; pk[pkn++] = (u8)(k >> 8); pk[pkn++] = (u8)~k; pk[pkn++] = (u8)(~k >> 8);
        for (int i = 0; i < k; i++) { a = (a + p[i]) % 65521; b = (b + a) % 65521; }
        copy(pk + pkn, p, k); pkn += k; p += k;
    } while (n);
    w32(pk + pkn, b << 16 | a); pkn += 4;
    struct obj* o = &objs[nobjs++];
    copy(o->sha, sha, 20); o->off = (u32)start; o->crc = crc(pk + start, pkn - start);
    pack_new = 1;
}
#define PACKF ".git/objects/pack/pack-kittix.pack"
#define IDXF ".git/objects/pack/pack-kittix.idx"
static void save(const char* path, const void* d, int n) { if (writefile(at(path), (const char*)d, n) < 0) die("can't write ", path); }
static void pack_save(void) {                         // the pack, and the sorted list of what is in it
    if (!pack_new) return;
    struct sha s;
    for (int gap = nobjs / 2; gap; gap /= 2)
        for (int i = gap; i < nobjs; i++) {
            struct obj t = objs[i]; int j = i;
            for (; j >= gap && cmp(objs[j - gap].sha, t.sha, 20) > 0; j -= gap) objs[j] = objs[j - gap];
            objs[j] = t;
        }
    w32(pk + 8, (u32)nobjs);
    sha_start(&s); sha_add(&s, pk, pkn); sha_end(&s, pk + pkn);
    u8 sum[20]; copy(sum, pk + pkn, 20);
    u8* x = scratch; int n = 8 + 1024;
    save(PACKF, pk, pkn + 20);
    copy(x, "\377tOc\0\0\0\2", 8);
    for (int b = 0, i = 0; b < 256; b++) { while (i < nobjs && objs[i].sha[0] <= b) i++; w32(x + 8 + 4 * b, (u32)i); }
    for (int i = 0; i < nobjs; i++) { copy(x + n, objs[i].sha, 20); n += 20; }
    for (int i = 0; i < nobjs; i++) { w32(x + n, objs[i].crc); n += 4; }
    for (int i = 0; i < nobjs; i++) { w32(x + n, objs[i].off); n += 4; }
    copy(x + n, sum, 20); n += 20;
    sha_start(&s); sha_add(&s, x, n); sha_end(&s, x + n);
    save(IDXF, x, n + 20);
    pack_new = 0;
}
static void pack_load(void) {
    int n = readfile(at(PACKF), (char*)pk, PACK_MAX), m = readfile(at(IDXF), (char*)scratch, PACK_MAX);
    if (n == PACK_MAX) die("the repository is too big (4 mb at most)", 0);
    if (n < 32) { copy(pk, "PACK\0\0\0\2\0\0\0\0", 12); pkn = 12; return; }
    const u8* x = scratch;
    nobjs = m > 1072 ? (int)be32(x + 1028) : -1;
    if (nobjs < 0 || nobjs > OBJS || m < 1072 + nobjs * 28) die("no list of objects: run git index-pack on " PACKF " elsewhere", 0);
    pkn = n - 20;
    for (int i = 0; i < nobjs; i++) {
        copy(objs[i].sha, x + 1032 + 20 * i, 20);
        objs[i].crc = be32(x + 1032 + 20 * nobjs + 4 * i); objs[i].off = be32(x + 1032 + 24 * nobjs + 4 * i);
        if (objs[i].off < 12 || objs[i].off >= (u32)pkn) die("the list of objects is damaged", 0);
    }
}

// ---- lists of files: a commit's tree, the index, the folder
static void sort(struct ent* e, int n) {
    for (int gap = n / 2; gap; gap /= 2)
        for (int i = gap; i < n; i++) {
            struct ent t = e[i]; int j = i;
            for (; j >= gap && strcmp(e[j - gap].path, t.path) > 0; j -= gap) e[j] = e[j - gap];
            e[j] = t;
        }
}
static struct ent* in(struct ent* e, int n, const char* path) {
    int a = 0, b = n;
    while (a < b) { int m = (a + b) / 2, c = strcmp(e[m].path, path); if (!c) return &e[m]; if (c < 0) a = m + 1; else b = m; }
    return 0;
}
static struct ent* new_ent(struct ent* e, int* n, const char* path) {
    if (*n == ENTS) die("too many files (3000 at most)", 0);
    if (strlen(path) >= PATH) die("the path is too long: ", path);
    e = &e[(*n)++];
    e->path[0] = 0; cat(e->path, PATH, path); e->mode = 0100644;
    return e;
}
static void tree_read(const u8* sha, const char* dir, struct ent* e, int* n) {
    static u8 hold[1 << 18]; static int used;         // the trees on the way down
    int from = used;
    get(sha, T_TREE);
    if (obj_n > (int)sizeof hold - used) die("the folders are too big", 0);
    copy(hold + used, obj, obj_n); used += obj_n;
    for (int i = from, end = used; i < end;) {
        u32 mode = 0; char path[256];
        while (i < end && hold[i] != ' ') mode = mode * 8 + hold[i++] - '0';
        const char* name = (const char*)hold + ++i;
        while (i < end && hold[i]) i++;
        if (i + 21 > end) die("damaged tree", 0);
        int bad = !name[0] || !strcmp(name, ".git") || !strcmp(name, "..") || !strcmp(name, ".");
        for (const char* c = name; *c; c++) bad |= *c == '/';
        if (bad) die("this repository has a forbidden file name", 0);
        path[0] = 0; cat(path, 256, dir); cat(path, 256, name);
        const u8* s = hold + i + 1;
        i += 21;
        if (mode == 0040000) { cat(path, 256, "/"); tree_read(s, path, e, n); }
        else { struct ent* t = new_ent(e, n, path); t->mode = mode; copy(t->sha, s, 20); }
    }
    used = from;
}
static void commit_tree(const u8* commit, u8* tree) {
    get(commit, T_COMMIT);
    if (obj_n < 46 || cmp(obj, "tree ", 5) || !unhex((char*)obj + 5, tree)) die("damaged commit", 0);
}
static void index_load(void) {
    int n = readfile(at(".git/index"), (char*)file, OBJ_MAX), o = 12;
    if (n < 32) return;
    int count = (int)be32(file + 8);
    if (cmp(file, "DIRC", 4) || be32(file + 4) < 2 || be32(file + 4) > 3) die("an index of a kind i don't know", 0);
    for (int i = 0; i < count; i++) {
        if (o + 63 > n) die("the index is damaged", 0);
        int l = 0, p = o + (file[o + 60] & 0x40 ? 64 : 62);   // version 3 can have two more bytes
        while (p + l < n - 1 && file[p + l]) l++;
        file[p + l] = 0;
        struct ent* e = new_ent(idx, &nidx, (char*)file + p);
        e->mode = be32(file + o + 24); copy(e->sha, file + o + 40, 20);
        o += (p - o + l + 8) / 8 * 8;
    }
}
static void index_save(void) {
    int o = 12; struct sha s;
    copy(file, "DIRC\0\0\0\2", 8); w32(file + 8, (u32)nidx);
    for (int i = 0; i < nidx; i++) {                  // times and sizes 0: git elsewhere looks at the files themselves
        int l = strlen(idx[i].path), len = (62 + l + 8) / 8 * 8;
        for (int k = 0; k < len; k++) file[o + k] = 0;
        w32(file + o + 24, idx[i].mode); copy(file + o + 40, idx[i].sha, 20);
        file[o + 61] = (u8)l;
        copy(file + o + 62, idx[i].path, l);
        o += len;
    }
    sha_start(&s); sha_add(&s, file, o); sha_end(&s, file + o);
    save(".git/index", file, o + 20);
}
static int fits(const char* path) {                   // can kittix have a file with that path here?
    int n = 0;
    for (const char* c = path; *c; c++) { n = *c == '/' ? 0 : n + 1; if (n > 31) return 0; }
    return strlen(root) + strlen(path) < 93;
}
static int module(const struct ent* e) { return (e->mode & 0170000) == 0160000; }   // another repository inside this one
// .gitignore in the main folder. shortcut: names, folders, * and ? only: no !, no **, no other .gitignore
static char ignore[8192];
static int glob(const char* p, const char* s) {       // does s (up to a /) fit p?
    for (; *p; p++, s++) {
        if (*p == '*') for (;; s++) { if (glob(p + 1, s)) return 1; if (!*s || *s == '/') return 0; }
        if (*p != *s && !(*p == '?' && *s && *s != '/')) return 0;
    }
    return !*s || *s == '/';
}
static int ignored(const char* path) {
    for (const char* l = ignore; *l;) {
        char p[64]; int n = 0, slash = 0;
        while (*l && *l != '\n') { if (*l != '\r' && n < 63) p[n++] = *l; l++; }
        if (*l) l++;
        while (n && (p[n - 1] == ' ' || p[n - 1] == '/')) n--;
        p[n] = 0;
        if (!n || p[0] == '#' || p[0] == '!') continue;
        for (int i = 0; i < n; i++) slash |= p[i] == '/';
        if (glob(p + (p[0] == '/'), path)) return 1;
        if (!slash) for (const char* c = path; *c; c++) if (*c == '/' && glob(p, c + 1)) return 1;
    }
    return 0;
}
static void walk(const char* dir) {
    static char names[1 << 16]; static int used;
    int from = used, n = listdir(at(dir), names + used, (int)sizeof names - used);
    if (n < 0) return;
    if (n >= (int)sizeof names - used) die("too many files in ", dir[0] ? dir : "the folder");
    used += n + 1;
    for (char* s = names + from; *s;) {
        char* e = s;
        while (*e != '\n') e++;
        *e = 0;
        if (strcmp(s, ".git/")) {
            char path[256] = "";
            cat(path, 256, dir); cat(path, 256, s);
            if (e[-1] == '/') walk(path);
            else if (strlen(path) < PATH) new_ent(work, &nwork, path);
        }
        s = e + 1;
    }
    used = from;
}
static int file_load(const char* path) { int n = readfile(at(path), (char*)file, OBJ_MAX); if (n == OBJ_MAX) die("over 2 mb, too big for git here: ", path); return n; }

// ---- refs
static int ref_read(const char* name, u8* sha) {      // a branch's commit. 0 = there is none
    char p[128] = ".git/refs/heads/", t[64];
    cat(p, 128, name);
    return readfile(at(p), t, 64) >= 40 && unhex(t, sha);
}
static void ref_write(const char* name, const u8* sha) {
    char p[128] = ".git/refs/heads/", t[42];
    cat(p, 128, name);
    hex(sha, t); t[40] = '\n';
    save(p, t, 41);
}
static int head_sha(u8* sha) { return ref_read(branch, sha); }
static void head_set(const char* name) {
    char t[128] = "ref: refs/heads/";
    cat(t, 128, name); cat(t, 128, "\n");
    save(".git/HEAD", t, strlen(t));
    branch[0] = 0; cat(branch, 64, name);
}
static int name_ok(const char* s) {
    for (const char* c = s; *c; c++) if (*c == '/' || *c <= ' ' || *c == ':' || *c == '~' || *c == '^' || *c == '\\') return 0;
    return s[0] && s[0] != '-' && s[0] != '.' && strlen(s) < 32;
}

static int is_dir(const char* path) { char b[4]; return listdir(path, b, 4) >= 0; }
static void open_repo(void) {                         // the repository this folder is in
    char t[128]; u8 c[20], tree[20];
    root[0] = 0; cat(root, PATH, cwd);
    while (!is_dir(at(".git"))) {
        int n = strlen(root);
        while (n && root[n - 1] != '/') n--;
        if (!n) die("not a git repository here. git init makes one, git clone <address> gets one", 0);
        root[n - 1] = 0;
    }
    pack_load(); index_load();
    int n = readfile(at(".git/HEAD"), t, 127);
    t[n > 0 ? n : 0] = 0;
    while (n > 0 && t[n - 1] <= ' ') t[--n] = 0;
    if (!starts(t, "ref: refs/heads/")) die("no branch is chosen here", 0);
    cat(branch, 64, t + 16);
    if (head_sha(c)) { commit_tree(c, tree); tree_read(tree, "", head, &nhead); }
    n = readfile(at(".gitignore"), ignore, (int)sizeof ignore - 1);
    ignore[n > 0 ? n : 0] = 0;
}
static void rel(const char* arg, char* out) {         // a path as typed -> in the repository (out: 256), "" = all of it
    char full[256] = "", t[258]; int n = 0;
    if (arg[0] != '/') { cat(full, 256, cwd); cat(full, 256, "/"); }
    cat(full, 256, arg);
    for (const char* s = full; *s;) {                 // without . and .. and double /
        while (*s == '/') s++;
        int l = 0;
        while (s[l] && s[l] != '/') l++;
        if (l == 2 && s[0] == '.' && s[1] == '.') { while (n && t[--n] != '/') { } }
        else if (l && !(l == 1 && s[0] == '.')) { t[n++] = '/'; copy(t + n, s, l); n += l; }
        s += l;
    }
    t[n] = 0;
    int r = strlen(root);
    if (!starts(t, root) || (t[r] && t[r] != '/')) die("outside the repository: ", arg);
    out[0] = 0; if (t[r]) cat(out, 256, t + r + 1);
}
static int under(const char* path, const char* dir) { int n = strlen(dir); return !n || (starts(path, dir) && (!path[n] || path[n] == '/')); }

// ---- the commands
static int changed(const struct ent* e) {             // the file of an index entry: 0 the same, 1 changed, 2 gone
    u8 s[20];
    if (!fits(e->path) || module(e)) return 0;        // never put there
    int n = file_load(e->path);
    if (n < 0) return 2;
    obj_name(T_BLOB, file, n, s);
    return cmp(s, e->sha, 20) != 0;
}
static int status(int show) {                         // -> how many changes (files git doesn't follow don't count)
    static const char* const word[] = { "", "    changed:  ", "    deleted:  " };
    u8 c[20]; int n = 0, m = 0, u = 0, i = 0, j = 0;
    if (show) { put("on branch ", branch, "\n"); if (!head_sha(c)) print("no commits yet\n"); }
    while (i < nhead || j < nidx) {                   // the last commit and the index, side by side
        int d = i == nhead ? 1 : j == nidx ? -1 : strcmp(head[i].path, idx[j].path);
        const char* w = d < 0 ? word[2] : d > 0 ? "    new file: " : cmp(head[i].sha, idx[j].sha, 20) || head[i].mode != idx[j].mode ? word[1] : 0;
        if (w && !n++ && show) print("in the next commit:\n");
        if (w && show) put(w, d < 0 ? head[i].path : idx[j].path, "\n");
        if (d <= 0) i++;
        if (d >= 0) j++;
    }
    for (i = 0; i < nidx; i++) {
        int d = changed(&idx[i]);
        if (!d) continue;
        if (!m++ && show) print("changed since (git add <file> takes them in, git restore <file> undoes them):\n");
        if (show) put(word[d], idx[i].path, "\n");
    }
    if (!show) return n + m;
    walk(""); sort(work, nwork);
    for (i = 0; i < nwork; i++) {
        if (in(idx, nidx, work[i].path) || ignored(work[i].path)) continue;
        if (!u++) print("not followed by git (git add <file> starts to):\n");
        put("    ", work[i].path, "\n");
    }
    if (!n && !m && !u) print("nothing changed\n");
    return n + m;
}
static void add(const char* arg) {
    char p[256]; int hits = 0, n = 0;
    rel(arg, p);
    for (int i = 0; i < nidx; i++) {                  // files that are gone leave the index
        int gone = under(idx[i].path, p) && fits(idx[i].path) && !module(&idx[i]) && readfile(at(idx[i].path), (char*)file, 1) < 0;
        hits += gone;
        if (!gone) idx[n++] = idx[i];
    }
    nidx = n;
    for (int i = 0; i < nwork; i++) {
        if (!under(work[i].path, p)) continue;
        struct ent* e = in(idx, n, work[i].path);
        if (!e && ignored(work[i].path)) continue;
        int len = file_load(work[i].path);
        if (len < 0) continue;
        hits++;
        if (!e) e = new_ent(idx, &nidx, work[i].path);   // after the first n, which stay sorted
        put_obj(T_BLOB, file, len, e->sha);
    }
    if (!hits && p[0]) die("no such file (or .gitignore has it): ", arg);
    sort(idx, nidx);
}
static void tree_write(int a, int b, int skip, u8* sha) {   // the tree of idx[a..b), whose paths share their first `skip` letters
    static u8 hold[1 << 18]; static int used;
    int from = used;
    while (a < b) {
        const char* name = idx[a].path + skip; int l = 0, e = a + 1; u8 s[20]; u32 mode = idx[a].mode;
        while (name[l] && name[l] != '/') l++;
        if (name[l]) {
            while (e < b && !cmp(idx[e].path, idx[a].path, skip + l + 1)) e++;
            tree_write(a, e, skip + l + 1, s);
            mode = 0040000;
        } else copy(s, idx[a].sha, 20);
        if (used + l + 32 > (int)sizeof hold) die("too many files in one folder", 0);
        for (int k = 15, some = 0; k >= 0; k -= 3) if (mode >> k || some) { hold[used++] = (u8)('0' + (mode >> k & 7)); some = 1; }
        hold[used++] = ' ';
        copy(hold + used, name, l); used += l; hold[used++] = 0;
        copy(hold + used, s, 20); used += 20;
        a = e;
    }
    put_obj(T_TREE, hold + from, used - from, sha);
    used = from;
}
static void settings(char* name, char* mail) {        // who commits (64 letters each), from ~/.gitconfig
    static char t[2048];
    int n = readfile("~/.gitconfig", t, 2047);
    t[n > 0 ? n : 0] = 0;
    name[0] = mail[0] = 0; cat(name, 64, "kittix"); cat(mail, 64, "kittix@localhost");
    for (char* s = t; *s;) {
        while (*s == ' ' || *s == '\t' || *s == '\n' || *s == '\r') s++;
        char* to = starts(s, "name") ? name : starts(s, "email") ? mail : 0;
        while (*s && *s != '=' && *s != '\n') s++;
        if (*s == '=' && to) {
            s++; n = 0;
            while (*s == ' ') s++;
            for (; *s && *s != '\n' && *s != '\r'; s++) if (n < 63 && *s != '<' && *s != '>') to[n++] = *s;
            to[n] = 0;
        }
        while (*s && *s != '\n') s++;
    }
}
static void config(const char* key, const char* val) {
    char t[512] = "", name[64], mail[64];
    settings(name, mail);
    char* old = !strcmp(key, "user.name") ? name : mail;
    if (!val[0]) { put(old, "\n", 0); return; }
    old[0] = 0; cat(old, 64, val);
    cat(t, 512, "[user]\n\tname = "); cat(t, 512, name); cat(t, 512, "\n\temail = "); cat(t, 512, mail); cat(t, 512, "\n");
    if (writefile("~/.gitconfig", t, strlen(t)) < 0) die("can't write ~/.gitconfig", 0);
}
static void commit(const char* msg) {
    static char t[2048]; char h[41], me[200] = "", name[64], mail[64]; u8 tree[20], parent[20], old[20], sha[20];
    int has = head_sha(parent);
    if (!msg[0]) die("say what changed: git commit -m what changed", 0);
    tree_write(0, nidx, 0, tree);
    if (has) commit_tree(parent, old);
    if (has ? !cmp(old, tree, 20) : !nidx) die("nothing to commit (git add <file> first)", 0);
    hex(tree, h); cat(t, 2048, "tree "); cat(t, 2048, h); cat(t, 2048, "\n");
    if (has) { hex(parent, h); cat(t, 2048, "parent "); cat(t, 2048, h); cat(t, 2048, "\n"); }
    settings(name, mail);
    cat(me, 200, name); cat(me, 200, " <"); cat(me, 200, mail); cat(me, 200, "> "); num(me + strlen(me), (u32)unixtime()); cat(me, 200, " +0000\n");
    cat(t, 2048, "author "); cat(t, 2048, me); cat(t, 2048, "committer "); cat(t, 2048, me);
    cat(t, 2048, "\n"); cat(t, 2048, msg); cat(t, 2048, "\n");
    put_obj(T_COMMIT, t, strlen(t), sha);
    pack_save();
    ref_write(branch, sha);
    hex(sha, h); h[7] = 0;
    put("[", branch, " "); put(h, "] ", msg); print("\n");
}
static void date(u32 s) {                             // 2026-12-16 21:40
    int d = (int)(s / 86400) + 719468, era = d / 146097, doe = d % 146097, yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    int doy = doe - (365 * yoe + yoe / 4 - yoe / 100), mp = (5 * doy + 2) / 153, mo = mp < 10 ? mp + 3 : mp - 9;
    int v[5] = { yoe + era * 400 + (mo <= 2), mo, doy - (153 * mp + 2) / 5 + 1, (int)(s % 86400 / 3600), (int)(s % 3600 / 60) };
    for (int i = 0; i < 5; i++) { if (i) print(i < 3 ? "-" : i == 3 ? " " : ":"); if (v[i] < 10) print("0"); print_int(v[i]); }
}
static void show_log(int max) {
    u8 c[20], next[20]; char h[41];
    if (!head_sha(c)) die("no commits yet", 0);
    while (max-- > 0) {
        if (find(c) < 0) { print("(older commits were not downloaded)\n"); return; }
        get(c, T_COMMIT);
        obj[obj_n < OBJ_MAX ? obj_n : OBJ_MAX - 1] = 0;
        hex(c, h); h[10] = 0;
        int more = 0; char *s = (char*)obj, *name = 0, *end = 0; u32 when = 0;
        while (*s && *s != '\n') {                    // the header's lines
            if (!more && starts(s, "parent ")) more = unhex(s + 7, next);
            if (starts(s, "author ")) {
                name = end = s + 7;
                while (*end && *end != '\n' && *end != '<') end++;
                char* m = end;
                while (*m && *m != '\n' && *m != '>') m++;
                if (*m == '>') for (m += 2; *m >= '0' && *m <= '9'; m++) when = when * 10 + (u32)(*m - '0');
            }
            while (*s && *s != '\n') s++;
            if (*s) s++;
        }
        print(h); print("  "); date(when); print("  "); if (name) write(name, (int)(end - name)); print("\n");
        while (*s == '\n') s++;
        while (*s) { int n = 0; while (s[n] && s[n] != '\n') n++; print("    "); write(s, n); print("\n"); s += n; if (*s) s++; }
        if (!more) return;
        copy(c, next, 20);
    }
}

// the lines that differ, with 3 lines around them. shortcut: long stretches that differ are shown as all old, then all new
static const char* dl[2][20000]; static int dll[2][20000];
static int lines(const char* t, int n, int k) {
    int c = 0;
    for (int i = 0; i < n && c < 20000;) { int l = 0; while (i + l < n && t[i + l] != '\n') l++; dl[k][c] = t + i; dll[k][c++] = l; i += l + 1; }
    return c;
}
static int same(int a, int b) { return dll[0][a] == dll[1][b] && !cmp(dl[0][a], dl[1][b], dll[0][a]); }
static void dline(const char* pre, int k, int i) { print(pre); write(dl[k][i], dll[k][i]); print("\n"); }
static void diff_one(const struct ent* e) {
    int n = file_load(e->path), bin = 0;
    if (n < 0) { put("deleted: ", e->path, "\n"); return; }
    get(e->sha, T_BLOB);
    for (int i = 0; i < n && i < 8000; i++) bin |= !file[i];
    for (int i = 0; i < obj_n && i < 8000; i++) bin |= !obj[i];
    put("--- a/", e->path, "\n"); put("+++ b/", e->path, "\n");
    if (bin) { print("not text\n"); return; }
    int a = lines((char*)obj, obj_n, 0), b = lines((char*)file, n, 1), s = 0, t = 0;
    while (s < a && s < b && same(s, s)) s++;
    while (t < a - s && t < b - s && same(a - 1 - t, b - 1 - t)) t++;
    int x = a - s - t, y = b - s - t;                 // what is left in the middle
    unsigned short* lcs = (unsigned short*)delta;     // the longest common part of what follows i, j
    int small = x < 4000 && y < 4000 && (x + 1) * (y + 1) <= OBJ_MAX / 2;
    #define L(i, j) lcs[(i) * (y + 1) + (j)]
    if (small) for (int i = x; i >= 0; i--) for (int j = y; j >= 0; j--)
        L(i, j) = i == x || j == y ? 0 : same(s + i, s + j) ? (unsigned short)(L(i + 1, j + 1) + 1) : L(i + 1, j) > L(i, j + 1) ? L(i + 1, j) : L(i, j + 1);
    int i = 0, j = 0, shown = -1;                     // shown: lines of the old file already printed, or passed
    while (i < x || j < y) {
        if (small && i < x && j < y && same(s + i, s + j)) { i++; j++; continue; }
        int from = s + i - 3 > 0 ? s + i - 3 : 0;
        if (from > shown) { print("@@ line "); print_int(s + j + 1); print(" @@\n"); } else from = shown;
        while (from < s + i) dline("  ", 0, from++);
        while ((i < x || j < y) && !(small && i < x && j < y && same(s + i, s + j))) {
            if (i < x && (j == y || !small || L(i + 1, j) >= L(i, j + 1))) dline("- ", 0, s + i++);
            else dline("+ ", 1, s + j++);
        }
        shown = s + i;
        for (int k = 0; k < 3 && shown < a; k++, shown++) {
            if ((i + k < x || j + k < y) && !(small && i + k < x && j + k < y && same(s + i + k, s + j + k))) break;   // the next change
            dline("  ", 0, shown);
        }
    }
}

static void mkdirs(const char* path) {                // the folders on the way to a file
    char t[256] = "";
    cat(t, 256, at(path));
    for (int i = strlen(root) + 1; t[i]; i++) if (t[i] == '/') { t[i] = 0; if (!is_dir(t)) makedir(t); t[i] = '/'; }
}
static int checkout_file(const struct ent* e) {       // 0 = kittix can't have it
    if (module(e)) return 0;
    if (!fits(e->path)) { put("left out, its name is too long for kittix: ", e->path, "\n"); return 0; }
    get(e->sha, T_BLOB);
    mkdirs(e->path);
    if (writefile(at(e->path), (char*)obj, obj_n) < 0) die("can't write ", e->path);
    return 1;
}
static void checkout(const char* name) {
    u8 c[20], tree[20];
    if (!ref_read(name, c)) die("no such branch: ", name);
    if (status(0)) die("there are changes that are not committed: commit or restore them first", 0);
    commit_tree(c, tree);
    nhead = 0; tree_read(tree, "", head, &nhead);
    for (int i = 0; i < nhead; i++)
        if (!in(idx, nidx, head[i].path) && fits(head[i].path) && readfile(at(head[i].path), (char*)file, 1) >= 0) die("a file that git doesn't follow is in the way: ", head[i].path);
    for (int i = 0; i < nidx; i++) if (!in(head, nhead, idx[i].path) && fits(idx[i].path)) removefile(at(idx[i].path));
    for (int i = 0; i < nhead; i++) {
        struct ent* e = in(idx, nidx, head[i].path);
        if (!e || cmp(e->sha, head[i].sha, 20)) checkout_file(&head[i]);
    }
    copy(idx, head, nhead * (int)sizeof *idx); nidx = nhead;
    index_save();
    head_set(name);
    put("on branch ", name, "\n");
}
static void init(const char* name, const char* remote) {   // an empty repository in root
    static const char* const dirs[] = { ".git", ".git/objects", ".git/objects/pack", ".git/objects/info", ".git/refs", ".git/refs/heads", ".git/refs/tags", 0 };
    static char conf[1200];
    if (strlen(root) > 60) die("the folder is too deep: kittix paths have at most 94 letters", 0);
    for (int i = 0; dirs[i]; i++) if (!is_dir(at(dirs[i])) && makedir(at(dirs[i])) < 0) die("can't write in ", root);
    cat(conf, 1200, "[core]\n\trepositoryformatversion = 0\n\tfilemode = false\n\tbare = false\n");
    if (remote) { cat(conf, 1200, "[remote \"origin\"]\n\turl = "); cat(conf, 1200, remote); cat(conf, 1200, "\n\tfetch = +refs/heads/*:refs/remotes/origin/*\n"); }
    save(".git/config", conf, strlen(conf));
    head_set(name);
}

// ---- clone: git's "smart" http, version 0
static void pack_index(void) {                        // names every object of a pack that just arrived
    int o = 12, n = (int)be32(pk + 8), done = 0, last = -1;
    static u8 ok[OBJS];
    if (n < 0 || n > OBJS) die("too many objects (16000 at most): try without --full", 0);
    for (nobjs = 0; nobjs < n; nobjs++) {             // where each one starts
        int start = o, type;
        obj_head(&o, &type);
        if (type == T_OFS) ofs_base(&o, start); else if (type == T_REF) o += 20;
        if (o >= pkn || inflate(o, delta, OBJ_MAX) < 0) die("a file in it is over 2 mb, or the download is damaged", 0);
        o = z;
        objs[nobjs].off = (u32)start; objs[nobjs].crc = crc(pk + start, o - start);
        for (int i = 0; i < 20; i++) objs[nobjs].sha[i] = 0;
    }
    while (done < n) {                                // a delta may need one that comes later
        if (done == last) die("the download is incomplete", 0);
        last = done;
        for (int i = 0; i < n; i++) {
            if (ok[i]) continue;
            int r = read_at((int)objs[i].off);
            if (r < 0) die("the download is damaged", 0);
            if (!r) continue;
            obj_name(obj_type, obj, obj_n, objs[i].sha);
            ok[i] = 1; done++;
        }
    }
    pack_new = 1;
}
static int pkt(const u8* p) { int v = 0; for (int i = 0; i < 4; i++) { int c = p[i]; v = v * 16 + (c <= '9' ? c - '0' : (c | 32) - 'a' + 10); } return v < 0 ? 0 : v; }
static void clone(const char* url, const char* dir, int full) {
    char base[512] = "", u[1024] = "", body[256] = "", name[64] = "main", h[42] = "", err[128], t[4]; u8 sha[20], tree[20]; struct sha s;
    if (!starts(url, "http://") && !starts(url, "https://")) cat(base, 512, "https://");
    cat(base, 512, url);
    int n = strlen(base);
    while (n && base[n - 1] == '/') base[--n] = 0;
    if (!dir) {                                       // named after the address
        static char d[64]; int e = n > 4 && !strcmp(base + n - 4, ".git") ? n - 4 : n, b = e, k = 0;
        while (b && base[b - 1] != '/') b--;
        while (b < e && k < 31) d[k++] = base[b++];
        dir = d;
    }
    if (dir[0] != '/') { cat(root, PATH, cwd); cat(root, PATH, "/"); }
    cat(root, PATH, dir);
    if (is_dir(root) ? listdir(root, t, 4) > 0 : readfile(root, t, 1) >= 0) die("that folder is already there: ", dir);
    cat(u, 1024, base); cat(u, 1024, "/info/refs?service=git-upload-pack");
    put("asking ", base, "\n");
    n = fetch(u, 0, (char*)pk, sizeof pk, err);
    if (n < 0) die("no answer: ", err);
    if (n < 18 || !starts((char*)pk + 4, "# service=")) die("there is no repository at that address (or it is private)", 0);
    for (int o = 0; o + 4 <= n;) {                    // "length sha name\0what the server can do"
        int l = pkt(pk + o); const char* r = (const char*)pk + o + 4;
        if (l < 4) { o += 4; continue; }
        if (o + l > n) break;
        if (l > 50 && !strcmp(r + 41, "HEAD")) {
            copy(h, r, 40);
            for (int i = 46; i < l - 30; i++) if (!cmp(r + i, "symref=HEAD:refs/heads/", 23)) {
                int k = 0;
                for (i += 23; r[i + k] > ' ' && k < 63; k++) name[k] = r[i + k];
                name[k] = 0;
            }
        }
        o += l;
    }
    if (!h[0] || !unhex(h, sha)) die("that repository is empty", 0);
    if (!name_ok(name)) { name[0] = 0; cat(name, 64, "main"); }
    cat(body, 256, "0000want "); cat(body, 256, h); cat(body, 256, " no-progress ofs-delta\n");
    n = strlen(body); body[2] = "0123456789abcdef"[n >> 4 & 15]; body[3] = "0123456789abcdef"[n & 15];
    if (!full) cat(body, 256, "000cdeepen 1");
    cat(body, 256, "00000009done\n");
    u[0] = 0; cat(u, 1024, base); cat(u, 1024, "/git-upload-pack");
    print("downloading\n");
    n = fetch(u, body, (char*)pk, sizeof pk, err);
    if (n < 0) die("the download failed: ", err);
    int o = 0;
    while (o + 4 <= n && cmp(pk + o, "PACK", 4)) { int l = pkt(pk + o); if (l >= 4 && !cmp(pk + o + 4, "ERR", 3)) die("the server refused", 0); o += l < 4 ? 4 : l; }
    if (o + 32 > n) die("the server sent no files", 0);
    if (n - o > PACK_MAX) die("the repository is over 4 mb", full ? ": try without --full" : 0);
    copy(pk, pk + o, n - o); pkn = n - o - 20;
    sha_start(&s); sha_add(&s, pk, pkn); sha_end(&s, tree);
    if (cmp(tree, pk + pkn, 20)) die("the download was cut off: the repository is over 4 mb", full ? ". try without --full" : 0);
    pack_index();
    if (!is_dir(root) && makedir(root) < 0) die("can't make the folder ", dir);
    init(name, base);
    pack_save();
    if (!full) { h[40] = '\n'; save(".git/shallow", h, 41); }
    ref_write(name, sha);
    commit_tree(sha, tree); tree_read(tree, "", idx, &nidx);
    int got = 0;
    for (int i = 0; i < nidx; i++) got += checkout_file(&idx[i]);
    index_save();
    print_int(got); put(" files in ", dir, "\n");
}

int main(int argc, char** argv) {
    const char *c = argc > 1 ? argv[1] : "", *a = argc > 2 ? argv[2] : "";
    static char rest[1024];                           // the words after -m or a setting's name, without quotes
    for (int i = 3; i < argc; i++) { if (i > 3) cat(rest, 1024, " "); cat(rest, 1024, argv[i]); }
    int rn = strlen(rest);
    if (rn > 1 && (rest[0] == '"' || rest[0] == '\'') && rest[rn - 1] == rest[0]) { rest[rn - 1] = 0; copy(rest, rest + 1, rn - 1); }
    if (getcwd(cwd, sizeof cwd) < 0) die("where am i?", 0);
    if (!strcmp(cwd, "/")) cwd[0] = 0;

    if (!strcmp(c, "init")) {
        cat(root, PATH, cwd);
        if (a[0]) { cat(root, PATH, "/"); cat(root, PATH, a); if (!is_dir(root) && makedir(root) < 0) die("can't make the folder ", a); }
        if (is_dir(at(".git"))) die("this is already a repository", 0);
        init("main", 0);
        put("a new repository in ", root, "\n");
    } else if (!strcmp(c, "clone") && a[0]) {
        int full = !strcmp(a, "--full");
        if (full && argc < 4) die("clone what?", 0);
        clone(argv[2 + full], argc > 3 + full ? argv[3 + full] : 0, full);
    } else if (!strcmp(c, "config") && (!strcmp(a, "user.name") || !strcmp(a, "user.email"))) config(a, rest);
    else if (!strcmp(c, "status")) { open_repo(); status(1); }
    else if (!strcmp(c, "add") && a[0]) {
        open_repo(); walk(""); sort(work, nwork);
        for (int i = 2; i < argc; i++) add(!strcmp(argv[i], "-A") ? root : argv[i]);
        pack_save(); index_save();
    } else if (!strcmp(c, "commit")) {
        open_repo();
        if (!strcmp(a, "-am")) { for (int i = 0; i < nidx; i++) new_ent(work, &nwork, idx[i].path); add(root); pack_save(); index_save(); }
        else if (strcmp(a, "-m")) die("git commit -m what changed", 0);
        commit(rest);
    } else if (!strcmp(c, "log")) { open_repo(); show_log(a[0] == '-' ? atoi(a + 1) : 10); }
    else if (!strcmp(c, "diff")) {
        char p[256] = "";
        open_repo(); if (a[0]) rel(a, p);
        for (int i = 0; i < nidx; i++) if (under(idx[i].path, p) && changed(&idx[i])) diff_one(&idx[i]);
    } else if (!strcmp(c, "restore") && a[0]) {
        open_repo();
        for (int i = 2; i < argc; i++) {
            char p[256]; int hits = 0;
            rel(argv[i], p);
            for (int k = 0; k < nidx; k++) if (under(idx[k].path, p)) { hits++; if (changed(&idx[k])) checkout_file(&idx[k]); }
            if (!hits) die("git doesn't follow that file: ", argv[i]);
        }
    } else if (!strcmp(c, "branch")) {
        u8 s[20]; static char names[4096];
        open_repo();
        if (a[0]) {
            if (!name_ok(a)) die("that can't be a branch's name: ", a);
            if (ref_read(a, s)) die("there is already a branch ", a);
            if (!head_sha(s)) die("commit something first", 0);
            ref_write(a, s);
            return 0;
        }
        int n = listdir(at(".git/refs/heads"), names, sizeof names);
        if (n < 0 || n >= (int)sizeof names) return 1;
        for (char* s = names; *s;) { char* e = s; while (*e != '\n') e++; *e = 0; put(strcmp(s, branch) ? "  " : "* ", s, "\n"); s = e + 1; }
    } else if (!strcmp(c, "checkout") && a[0]) { open_repo(); checkout(a); }
    else {
        print("git init [folder]             starts a repository\n"
              "git clone [--full] <address>  gets one from the internet. --full: with its whole history\n"
              "git status                    what changed\n"
              "git diff [file]               the lines that changed\n"
              "git add <file or .>           takes changes into the next commit\n"
              "git commit -m <what changed>  -am: takes in every change first\n"
              "git log [-number]             the last commits\n"
              "git restore <file>            undoes changes that were not added\n"
              "git branch [name]             lists the branches, or makes one\n"
              "git checkout <branch>         goes to a branch\n"
              "git config user.name <name>   who commits; user.email too\n");
        return argc > 1;
    }
    return 0;
}
