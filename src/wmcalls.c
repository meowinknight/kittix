// wmcalls.c - the system calls a whole desktop needs besides its screen and windows (wmhost.c): files, the
// kernel's shell, the network, users, what the pc is like. the main side does them between the window manager's
// turns, unpaged and on the big kernel stack. the window manager is a program like any other: every pointer,
// path and name it passes is checked here, and it may do only what the user who logged in may do.
#include "kernel.h"
#include "gfx.h"
#include "input.h"
#include "prog.h"
#include "wmhost.h"

static void cut(char* to, const char* s, int max) { int i = 0; while (s[i] && i < max - 1) { to[i] = s[i]; i++; } to[i] = 0; }

// ---- files. the desktop names them by path: it never sees the kernel's own structures
static void path_of(const struct FSNode* n, char* out, int max) {
    const struct FSNode* up[32];
    int k = 0, o = 0;
    while (n != root_dir && k < 32) { up[k++] = n; n = n->parent; }
    if (!k) out[o++] = '/';
    while (k--) { if (o < max - 1) out[o++] = '/'; for (const char* s = up[k]->name; *s && o < max - 1; s++) out[o++] = *s; }
    out[o] = 0;
}
static int inside(const struct FSNode* n, const struct FSNode* anc) {
    for (; ; n = n->parent) { if (n == anc) return 1; if (n == root_dir) return 0; }
}
static int list(struct wm_file* to, int n, int max, const struct FSNode* f, int depth) {
    if (n >= max || depth > 60) return n;             // shortcut: files past max are missing from the desktop, pass a bigger buffer then
    struct wm_file* o = &to[n++];
    o->id = (uint32_t)f; o->gen = f->gen; o->depth = (uint8_t)depth;
    o->is_dir = f->is_dir != 0; o->sys = f->sys; o->binary = !f->is_dir && f->size > strlen(f->data);   // a 0 byte inside
    o->len = f->is_dir ? 0 : f->size ? f->size : (uint32_t)strlen(f->data);
    memcpy(o->name, f->name, 32);
    for (const struct FSNode* c = f->first_child; c; c = c->next_sibling) n = list(to, n, max, c, depth + 1);
    return n;
}
static int name_ok(const char* s) {
    int n = (int)strlen(s);
    if (n < 1 || n > 31 || !strcmp(s, ".") || !strcmp(s, "..")) return 0;
    for (; *s; s++) if (*s <= 32 || *s >= 127 || *s == '/' || *s == '|' || *s == '>' || *s == '<') return 0;
    return 1;
}
static int file_op(uint32_t op, const char* path, const char* name) {
    struct FSNode* f = path ? vfs_lookup(path) : 0;
    if (!f) return -1;
    switch (op) {
        case WF_FILE: case WF_DIR: return name && name_ok(name) && f->is_dir && vfs_create(f, name, op == WF_DIR) ? 0 : -1;
        case WF_DELETE:
            if (!vfs_can_delete(f)) return -1;
            if (inside(current_dir, f)) current_dir = f->parent;
            return vfs_delete(f) ? 0 : -1;
        case WF_RENAME:
            if (!name || !name_ok(name) || !vfs_can_delete(f)) return -1;
            for (struct FSNode* c = f->parent->first_child; c; c = c->next_sibling) if (c != f && !strcmp(c->name, name)) return -1;
            strcpy(f->name, name);
            vfs_version++;
            return 0;
        case WF_MOVE: case WF_COPY: {
            char dir[1024];
            int n = name ? (int)strlen(name) : 0, s = n;
            while (s && name[s - 1] != '/') s--;
            if (!s || n >= (int)sizeof dir || !name_ok(name + s)) return -1;
            memcpy(dir, name, (uint32_t)s); dir[s] = 0;
            struct FSNode* to = vfs_lookup(dir);
            return to && to->is_dir && !(op == WF_MOVE ? vfs_move_to : vfs_copy_to)(f, to, name + s) ? 0 : -1;
        }
        case WF_CAN_WRITE: return vfs_can_write(f) ? 0 : -1;
        case WF_CAN_DELETE: return vfs_can_delete(f) ? 0 : -1;
        default: return -1;
    }
}

// ---- a shell command, its output into the desktop's memory. the desktop gets turns while it downloads
static struct { int on; char line[256]; char* out; int max, n; uint32_t got, shown; } job;
static void job_out(char c) { if (job.n < job.max - 1) job.out[job.n++] = c; }
static void job_progress(uint32_t got) {
    job.got = got;
    if (pit_ticks - job.shown < PIT_HZ / 10 || prog_req[0]) return;   // prog_req: it waits for something else, after the command
    job.shown = pit_ticks;
    prog_slice(prog_wm);
}
int wm_job(uint32_t* got) { *got = job.got; return job.on; }
// commands that take over the text screen or ask questions can't run behind a desktop
static int needs_screen(const char* p) {
    static const char* const no[] = { "viw", "su", "passwd", "installtod", "mkkfs" };
    for (;;) {
        while (*p == ' ') p++;
        if (!strncmp(p, "sudo ", 5)) { p += 5; continue; }
        char t[16]; int n = 0;
        while (*p && *p != ' ' && *p != '|' && *p != '>' && n < 15) t[n++] = *p++;
        t[n] = 0;
        for (uint32_t i = 0; i < sizeof no / sizeof no[0]; i++) if (!strcmp(t, no[i])) return 1;
        while (*p && *p != '|') p++;
        if (!*p++) return 0;
    }
}
void wm_job_run(void) {
    if (!job.on) return;
    print_hook = job_out;
    http_progress = job_progress;
    if (needs_screen(job.line)) print("that command needs the full text screen: leave the desktop with F10 and run it there.\n");
    else execute_line(job.line);
    http_progress = 0;
    print_hook = 0;
    job.out[job.n] = 0;
    job.on = 0;
}

// ---- the network: one download at a time, going on while the desktop does other things
static struct { int on, done, len, rest; uint32_t got; const char* err; char url[net_url_max]; char* body; } get;
static void fetch_stop(void) {
    if (get.on) net_fetch_stop();
    if (get.body) kfree(get.body);
    get.on = 0; get.body = 0;
}
static int fetch_start(const struct wm_fetch* u) {
    if (get.on || u->max < 1) return -1;
    char* buf = prog_mem((uint32_t)u->buf, (uint32_t)u->max);
    const char* body = u->body ? prog_str((uint32_t)u->body) : 0;
    if (!buf || (u->body && !body)) return -1;
    cut(get.url, u->url, net_url_max);
    if (body) {                                       // our own copy: the desktop can't change it half way
        uint32_t n = (uint32_t)strlen(body);
        get.body = kmalloc(n + 1);
        if (!get.body) return -1;
        memcpy(get.body, body, n); get.body[n] = 0;
    }
    get.on = body ? net_fetch_post(get.url, get.body, buf, u->max) : u->page ? net_fetch_start_page(get.url, buf, u->max) : net_fetch_start(get.url, buf, u->max);
    get.done = 0; get.got = 0;
    if (!get.on) fetch_stop();
    return get.on ? 0 : -1;
}
int wm_fetch_poll(void) {                             // every round: 1 = something is loading
    if (!get.on || get.done) return 0;
    get.done = !net_fetch_poll(&get.len, &get.err, &get.got);
    return 1;
}

// ---- the rest
static void info(struct wm_info* o) {
    memset(o, 0, sizeof *o);
    o->logged = wm_logged;
    o->mouse = wm_mouse; o->phone = wm_phone;
    clock_read(&o->hour, &o->min, &o->day, &o->month, &o->year);
    long long ms = now_ms();
    o->ms_lo = (uint32_t)ms; o->ms_hi = (uint32_t)((unsigned long long)ms >> 32);
    cut(o->version, KITTIX_VERSION, sizeof o->version);
    if (!wm_logged) return;
    o->user = current_user; o->superuser = users[current_user].is_superuser;
    cut(o->name, users[current_user].name, sizeof o->name);
    path_of(user_home(current_user), o->home, sizeof o->home);
    path_of(current_dir, o->cwd, sizeof o->cwd);
    cut(o->prompt, vfs_prompt_name(), sizeof o->prompt);
    o->heap_used = heap_offset; o->heap_size = heap_size; o->free_mem = ram_free_size;
    for (int t = 0; t < PROG_MAX; t++) if (t != prog_wm && prog_state(t) == 1) o->programs++;
    o->programs_max = PROG_MAX - 1;
    o->ndisks = ata_device_count;
    for (int i = 0; i < ata_device_count && i < 4; i++) {
        cut(o->disk[i].name, ata_devices[i].name, 16); cut(o->disk[i].model, ata_devices[i].model, 41);
        o->disk[i].mb = ata_devices[i].sectors / 2048;
    }
    cpu_get_brand(o->cpu);
    cut(o->warning, kfs_warning, sizeof o->warning);
    const char* v;
    if ((o->newer = sys_newer(&v)) != 0) cut(o->newest, v, sizeof o->newest);
}
static int login(const char* name, const char* pw) {
    int i = user_find(name);
    if (wm_logged || i < 0 || !pw_check(i, pw)) return -1;
    current_user = i;
    current_dir = user_home(i);
    wm_logged = 1;
    return 0;
}

void wm_calls_open(void) { memset(&job, 0, sizeof job); memset(&get, 0, sizeof get); }
void wm_calls_close(void) { fetch_stop(); print_hook = 0; http_progress = 0; }

// the window manager's waiting call, if it has one
void wm_service(void) {
    static struct Pic pics[96]; static int npics;
    uint32_t n = prog_req[0], a = prog_req[1], b = prog_req[2], c = prog_req[3];
    int ret = -1;
    if (!n) return;
    if (!wm_logged && n != SYS_WM_MEM && n != SYS_WM_MODE && n != SYS_WM_POINTER && n != SYS_WM_LOGIN && n != SYS_WM_INFO &&
        n != SYS_WM_PICS && n != SYS_WM_PIC) { prog_wm_answer(-1); return; }   // the login screen: the wallpaper may be a picture
    switch (n) {
        case SYS_WM_MEM: ret = (int)prog_wm_mem; break;
        case SYS_WM_MODE: ret = (int)a > 0 && (int)b > 0 && (c ? gfx_mode_ok((int)a, (int)b) : wm_mode((int)a, (int)b)) ? 0 : -1; break;
        case SYS_WM_POINTER: wm_pointer((int)a, (int)b, (int)c); ret = 0; break;
        case SYS_WM_LOGIN: { const char* u = prog_str(a), *p = prog_str(b); if (u && p && strlen(u) < 32 && strlen(p) < 64) ret = login(u, p); break; }
        case SYS_WM_INFO: { struct wm_info* o = prog_mem(a, sizeof *o); if (o) { info(o); ret = 0; } break; }
        case SYS_WM_SHELL: {
            const char* s = prog_str(a);
            char* out = (int)c > 0 ? prog_mem(b, c) : 0;
            if (!s || !out || strlen(s) >= sizeof job.line) break;
            strcpy(job.line, s);
            job.out = out; job.max = (int)c; job.n = 0; job.got = 0; job.shown = pit_ticks; job.on = 1;   // wm_job_run starts it
            ret = 0;
            break;
        }
        case SYS_WM_FILES: {
            if (c == vfs_version || (int)b < 2 || b > 1u << 20) break;
            struct wm_file* to = prog_mem(a, b * sizeof *to);
            if (!to) break;
            ret = list(to, 1, (int)b, root_dir, 0);
            memset(&to[0], 0, sizeof to[0]); to[0].id = vfs_version;   // the first entry: the version of this list
            break;
        }
        case SYS_WM_FILEOP: ret = file_op(a, prog_str(b), c ? prog_str(c) : 0); break;
        case SYS_WM_FETCH: {
            const struct wm_fetch* u = a ? prog_mem(a, sizeof *u) : 0;
            if (!a) { fetch_stop(); ret = 0; } else if (u) ret = fetch_start(u);
            break;
        }
        case SYS_WM_FETCHED: {
            struct wm_fetched* o = prog_mem(a, sizeof *o);
            if (!o || !get.on) break;
            o->got = get.got;
            if (!get.done) { ret = 1; break; }
            o->len = get.len; cut(o->err, get.err, sizeof o->err); cut(o->url, get.url, sizeof o->url);
            fetch_stop();
            ret = 0;
            break;
        }
        case SYS_WM_PICS: {
            struct Pic* to = (int)b > 0 && b <= 96 ? prog_mem(a, b * sizeof *to) : 0;
            if (!to) break;
            npics = pics_find(pics, 96);
            ret = npics < (int)b ? npics : (int)b;
            memcpy(to, pics, (uint32_t)ret * sizeof *to);
            break;
        }
        case SYS_WM_PIC: {                            // only one that SYS_WM_PICS listed: it names places on the disk
            const struct Pic* p = prog_mem(a, sizeof *p);
            uint8_t* to = (int)c > 0 ? prog_mem(b, c) : 0;
            for (int i = 0; p && to && i < npics; i++) if (!memcmp(&pics[i], p, sizeof *p)) { ret = pic_read(&pics[i], to, c); break; }
            break;
        }
        case SYS_WM_PKGS: { struct pkg_row* r = (int)b > 0 && b <= 1024 ? prog_mem(a, b * sizeof *r) : 0; if (r) ret = pkg_rows(r, (int)b); break; }
        default: break;
    }
    prog_wm_answer(ret);
}
