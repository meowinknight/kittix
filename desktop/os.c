// os.c - the desktop's system calls (see os.h)
#include "os.h"
#include "gfx.h"

struct wm_info os;
int os_zone;                                          // half hours to add to the pc's clock, -24..28
static void clock_shift(void) {
    static const unsigned char len[12] = { 31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31 };
    if (os.month < 1 || os.month > 12) return;
    int t = os.hour * 60 + os.min + os_zone * 30;
    if (t < 0) {
        t += 1440;
        if (--os.day < 1) {
            if (--os.month < 1) { os.month = 12; os.year--; }
            os.day = len[os.month - 1] + (os.month == 2 && os.year % 4 == 0);
        }
    } else if (t >= 1440) {
        t -= 1440;
        if (++os.day > len[os.month - 1] + (os.month == 2 && os.year % 4 == 0)) {   // the cmos only knows 2000..2099
            os.day = 1;
            if (++os.month > 12) { os.month = 1; os.year++; }
        }
    }
    os.hour = t / 60; os.min = t % 60;
}
static long long ms_base;                             // js_host_now_ms() when the ticks were 0

uint32_t os_ticks(void) { return (uint32_t)sys3(SYS_TICKS, 0, 0, 0) / (1000 / PIT_HZ); }
void os_refresh(void) {
    sys3(SYS_WM_INFO, (int)&os, 0, 0);
    clock_shift();
    ms_base = (long long)((unsigned long long)os.ms_hi << 32 | os.ms_lo) - (long long)os_ticks() * (1000 / PIT_HZ);
}
long long js_host_now_ms(void) { return ms_base + (long long)os_ticks() * (1000 / PIT_HZ); }
int os_login(const char* name, const char* pw) {
    if (sys3(SYS_WM_LOGIN, (int)name, (int)pw, 0)) return 0;
    os_refresh();
    return 1;
}
int os_event(struct wm_event* e, int ms) { return sys3(SYS_WM_EVENT, (int)e, ms, 0) == 1; }

// ---- the screen
int gfx_set_mode(int w, int h) {
    if (sys3(SYS_WM_MODE, w, h, 0)) return 0;
    sys3(SYS_WM_SCREEN, (int)&gfx_w, (int)&gfx_h, 0);
    memset(gfx_back(), 0, (uint32_t)gfx_w * (uint32_t)gfx_h * 4);
    gfx_clip_reset();
    return 1;
}
int gfx_mode_ok(int w, int h) { return !sys3(SYS_WM_MODE, w, h, 1); }
void gfx_present(int x, int y, int w, int h) {
    if (x < 0) { w += x; x = 0; }
    if (y < 0) { h += y; y = 0; }
    if (w > 0 && h > 0) sys3(SYS_WM_SHOW, (int)gfx_back(), x | y << 16, w | h << 16);
}
static int pointer = cur_arrow;
void gfx_cursor(int shape) { if (shape != pointer) sys3(SYS_WM_POINTER, pointer = shape, -1, 0); }
void os_speed(int mouse_speed, int accel) { sys3(SYS_WM_POINTER, -1, mouse_speed, accel + 1); }

// ---- libc-ish
int strcmp(const char* a, const char* b) { while (*a && *a == *b) { a++; b++; } return (unsigned char)*a - (unsigned char)*b; }
int strncmp(const char* a, const char* b, size_t n) {
    for (; n; a++, b++, n--) if (*a != *b || !*a) return (unsigned char)*a - (unsigned char)*b;
    return 0;
}
void strcpy(char* to, const char* s) { while ((*to++ = *s++)) { } }
size_t strlen(const char* s) { size_t n = 0; while (s[n]) n++; return n; }

// ---- memory: a list of free blocks, by address. each block in use has its size in the 16 bytes before it
struct block { uint32_t size; struct block* next; uint32_t pad[2]; };
static struct block* free_list;
uint32_t fx_mem, photo_mem, ram_free_base, ram_free_size;
void* kmalloc(size_t n) {
    if (n > 0x7FFFFFFF) return 0;
    uint32_t need = ((uint32_t)n + 15 + sizeof(struct block)) & ~15u;
    for (struct block** p = &free_list; *p; p = &(*p)->next) {
        struct block* b = *p;
        if (b->size < need) continue;
        if (b->size - need >= 64) {                   // the rest stays free
            struct block* r = (struct block*)((char*)b + need);
            r->size = b->size - need; r->next = b->next;
            *p = r; b->size = need;
        } else *p = b->next;
        memset(b + 1, 0, n);
        return b + 1;
    }
    return 0;
}
void kfree(void* q) {
    if (!q) return;
    struct block* b = (struct block*)q - 1, *prev = 0, *c = free_list;
    while (c && c < b) { prev = c; c = c->next; }
    b->next = c;
    if (prev) prev->next = b; else free_list = b;
    if (c && (char*)b + b->size == (char*)c) { b->size += c->size; b->next = c->next; }
    if (prev && (char*)prev + prev->size == (char*)b) { prev->size += b->size; prev->next = b->next; }
}
static uint32_t carve(uint32_t bytes, uint32_t leave) {   // off the front of the extra memory, if enough stays. 0 = no
    if (ram_free_size < bytes + leave) return 0;
    uint32_t at = ram_free_base;
    ram_free_base += bytes; ram_free_size -= bytes;
    return at;
}
void os_open(void) {
    int got = sys3(SYS_WM_MEM, 0, 0, 0);
    ram_free_base = WM_MEM_AT;
    ram_free_size = got == -1 ? 0 : (uint32_t)got;
    uint32_t heap = ram_free_size / 8 & ~15u;
    if (heap > (128u << 20)) heap = 128u << 20;
    if (heap >= 64) { free_list = (struct block*)carve(heap, 0); free_list->size = heap; free_list->next = 0; }
    fx_mem = carve(FX_BYTES, 64u << 20);
    photo_mem = carve(PHOTO_BYTES, 128u << 20);
    sys3(SYS_WM_SCREEN, (int)&gfx_w, (int)&gfx_h, 0);
    gfx_clip_reset();
    os_refresh();
}

// ---- files
enum { files_max = 32768, buckets = 4096 };
static struct wm_file* files;
static struct FSNode* bucket[buckets];                // by id, along ->same
static uint32_t version, round_no;                    // of the tree we have
static struct FSNode nothing = { .name = "/", .is_dir = 1, .parent = &nothing };
struct FSNode* root_dir = &nothing;                   // until the first sync, and if there is no memory for one

static void data_drop(struct FSNode* n) { kfree(n->data); n->data = 0; }
static void sync(void) {
    static struct FSNode *dir[64], *last[64];
    if (!files && !(files = kmalloc(files_max * sizeof *files))) return;
    int n = sys3(SYS_WM_FILES, (int)files, files_max, (int)version);
    if (n < 2) return;                                // no change (or nobody is logged in)
    version = files[0].id;
    round_no++;
    for (int i = 1; i < n; i++) {
        const struct wm_file* f = &files[i];
        uint32_t k = (f->id >> 4) % buckets;
        struct FSNode* o = bucket[k];
        while (o && o->id != f->id) o = o->same;
        if (!o) {
            if (!(o = kmalloc(sizeof *o))) break;
            o->id = f->id; o->same = bucket[k]; bucket[k] = o;
        }
        if (o->gen != f->gen) { data_drop(o); o->mark = 0; }
        memcpy(o->name, f->name, 32); o->name[31] = 0;
        o->gen = f->gen; o->len = f->len; o->is_dir = f->is_dir; o->sys = f->sys; o->binary = f->binary;
        o->first_child = o->next_sibling = 0; o->seen = round_no;
        int d = f->depth;
        dir[d] = o; last[d] = 0;
        if (!d) { o->parent = o; root_dir = o; continue; }
        o->parent = dir[d - 1];
        if (last[d - 1]) last[d - 1]->next_sibling = o; else dir[d - 1]->first_child = o;
        last[d - 1] = o;
    }
    for (int k = 0; k < buckets; k++) for (struct FSNode* o = bucket[k]; o; o = o->same)
        if (o->seen != round_no && o->parent) { o->gen ^= 0x80000000u; o->mark = 0; o->parent = 0; o->first_child = o->next_sibling = 0; data_drop(o); }   // deleted
}
static const char* path_of(const struct FSNode* n, char* out, int max) {
    const struct FSNode* up[64];
    int k = 0, o = 0;
    while (n && n != root_dir && k < 64) { up[k++] = n; n = n->parent; }
    if (!k) out[o++] = '/';
    while (k--) { if (o < max - 1) out[o++] = '/'; for (const char* s = up[k]->name; *s && o < max - 1; s++) out[o++] = *s; }
    out[o] = 0;
    return out;
}
static struct FSNode* walk(struct FSNode* cur, const char* path) {
    while (cur && *path) {
        while (*path == '/') path++;
        int n = 0;
        while (path[n] && path[n] != '/') n++;
        if (!n) break;
        if (n == 2 && path[0] == '.' && path[1] == '.') cur = cur->parent;
        else if (n != 1 || path[0] != '.') {
            struct FSNode* c = cur->first_child;
            while (c && (strncmp(c->name, path, (size_t)n) || (n < 32 && c->name[n]))) c = c->next_sibling;
            cur = c;
        }
        path += n;
    }
    return cur;
}
struct FSNode* vfs_lookup(const char* path) {
    sync();
    if (path[0] == '/') return walk(root_dir, path);
    if (path[0] == '~' && (!path[1] || path[1] == '/')) return walk(walk(root_dir, os.home), path + 1);
    return walk(walk(root_dir, os.cwd), path);
}
const char* vfs_data(struct FSNode* f) {
    char p[1024];
    sync();
    if (f->data && f->data_at == version) return f->data;
    data_drop(f);
    if (!(f->data = kmalloc(f->len + 1))) return 0;
    f->data_at = version;
    if (f->len && sys3(SYS_READFILE, (int)path_of(f, p, sizeof p), (int)f->data, (int)f->len) != (int)f->len) { data_drop(f); return 0; }
    return f->data;
}
static int op(int what, const struct FSNode* n, const char* name) {
    char p[1024];
    int ok = !sys3(SYS_WM_FILEOP, what, (int)path_of(n, p, sizeof p), (int)name);
    if (what != WF_CAN_WRITE && what != WF_CAN_DELETE) { sync(); os_refresh(); }   // the shell's folder may have moved
    return ok;
}
struct FSNode* vfs_create(struct FSNode* parent, const char* name, int is_dir) { return op(is_dir ? WF_DIR : WF_FILE, parent, name) ? walk(parent, name) : 0; }
int vfs_delete(struct FSNode* n) { return op(WF_DELETE, n, 0); }
int vfs_rename(struct FSNode* n, const char* name) { return op(WF_RENAME, n, name); }
int vfs_put(struct FSNode* n, struct FSNode* to, const char* name, int move) {
    char p[1024];
    int k = (int)strlen(path_of(to, p, sizeof p - 33));
    if (k > 1) p[k++] = '/';
    strcpy(p + k, name);
    return op(move ? WF_MOVE : WF_COPY, n, p);
}
int vfs_can_write(const struct FSNode* n) { return op(WF_CAN_WRITE, n, 0); }
int vfs_can_delete(const struct FSNode* n) { return op(WF_CAN_DELETE, n, 0); }
int vfs_write(struct FSNode* f, const void* d, uint32_t len) {
    char p[1024];
    int ok = sys3(SYS_WRITEFILE, (int)path_of(f, p, sizeof p), (int)d, (int)len) >= 0;
    sync();
    return ok;
}

void vfs_touch(const char* path) { if (!vfs_lookup(path)) { sys3(SYS_WRITEFILE, (int)path, (int)"", 0); } }

void os_shell(const char* line, char* out, int max, void (*progress)(uint32_t got)) {
    int got = 0;
    out[0] = 0;
    if (sys3(SYS_WM_SHELL, (int)line, (int)out, max)) return;
    while (sys3(SYS_WM_JOB, (int)&got, 0, 0) == 1) if (progress) progress((uint32_t)got);
    os_refresh();
}

// ---- the network
static struct wm_fetch req; static struct wm_fetched res; static char* req_url;
static int fetch(char* url, char* buf, int max, int page, const char* body) {
    size_t n = strlen(url);
    if (n >= sizeof req.url) return 0;
    memcpy(req.url, url, n + 1);
    req.buf = buf; req.max = max; req.page = page; req.body = body;
    req_url = url;
    return !sys3(SYS_WM_FETCH, (int)&req, 0, 0);
}
int net_fetch_start(char* url, char* buf, int max) { return fetch(url, buf, max, 0, 0); }
int net_fetch_start_page(char* url, char* buf, int max) { return fetch(url, buf, max, 1, 0); }
int net_fetch_post(char* url, const char* body, char* buf, int max) { return fetch(url, buf, max, 1, body); }
void net_fetch_stop(void) { sys3(SYS_WM_FETCH, 0, 0, 0); }
int net_fetch_poll(int* len, const char** err, uint32_t* got) {
    int r = sys3(SYS_WM_FETCHED, (int)&res, 0, 0);
    *got = res.got;
    if (r == 1) return 1;
    *len = r ? -1 : res.len; *err = r ? "nothing is loading" : res.err;
    if (!r) strcpy(req_url, res.url);
    return 0;
}

int pics_find(struct Pic* out, int max) { int n = sys3(SYS_WM_PICS, (int)out, max, 0); return n < 0 ? 0 : n; }
int pic_read(const struct Pic* p, uint8_t* buf, uint32_t max) { return sys3(SYS_WM_PIC, (int)p, (int)buf, (int)max); }
