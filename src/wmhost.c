// wmhost.c - window managers that are programs. `wm <name>` runs /bin/<name> (or /usr/bin, a path) as the
// window manager: it runs in ring 3 like every program, gets what happens as events and draws the screen
// through the SYS_WM_ calls (syscalls.h, programs/kittix_wm.h). the kernel keeps the display, the pointer and
// the programs, so a window manager that crashes or hangs (f10) only ends its own session.
// the built-in desktop (wm.c) doesn't use this.
#include "kernel.h"
#include "gfx.h"
#include "input.h"
#include "prog.h"

enum { ev_max = 128, ev_keep = 32 };                  // ev_keep: room text leaves free for keys and the rest
static struct wm_event ev[ev_max];
static int ev_head, ev_n;
static struct { int own, w, h, paint, mx, my, mb; const uint32_t* px; } cl[PROG_MAX];   // the programs it started
static char said[512]; static int said_n;             // what the window manager printed: shown when it's over

static struct wm_event* ev_put(int type, int win) {   // 0 = full
    if (ev_n == ev_max) return 0;
    struct wm_event* e = &ev[(ev_head + ev_n++) % ev_max];
    memset(e, 0, sizeof *e);
    e->type = type; e->win = win;
    return e;
}
static void ev_text(struct wm_event* e, const char* s) {
    uint32_t i = 0;
    while (s[i] && i < sizeof e->text - 1) { e->text[i] = s[i]; i++; }
    e->text[i] = 0;
}

// ---- what the other programs do, as events
static int host_out(int t, const char* s, int n) {
    if (t == prog_wm) { for (int i = 0; i < n && said_n < (int)sizeof said - 1; i++) said[said_n++] = s[i]; return n; }
    int done = 0;
    while (done < n) {
        struct wm_event* e = ev_n ? &ev[(ev_head + ev_n - 1) % ev_max] : 0;
        int l = e && e->type == WM_TEXT && e->win == t ? (int)strlen(e->text) : -1;
        if (l < 0 || l == (int)sizeof e->text - 1) {
            if (ev_n >= ev_max - ev_keep) return done;
            e = ev_put(WM_TEXT, t); l = 0;
        }
        for (; done < n && l < (int)sizeof e->text - 1; done++) if (s[done]) e->text[l++] = s[done];
    }
    return done;
}
static void host_clear(int t) { if (t != prog_wm) ev_put(WM_CLEAR, t); }
static int host_open(int t, int w, int h, const char* title) {
    if (t == prog_wm) return -1;
    if (cl[t].w) return w == cl[t].w && h == cl[t].h ? 0 : -1;   // one window each, and it keeps its size
    struct wm_event* e = ev_put(WM_OPEN, t);
    if (!e) return -1;
    e->a = cl[t].w = w; e->b = cl[t].h = h;
    ev_text(e, title);
    return 0;
}
static void host_show(int t, const uint32_t* px) { cl[t].px = px; cl[t].paint = 1; }
static int host_mouse(int t, int* x, int* y) { *x = cl[t].mx; *y = cl[t].my; return cl[t].mb; }
static const struct prog_hooks host = { host_out, host_clear, host_open, host_show, host_mouse };

// ---- the window manager's system calls. prog.c only passes on those of the task prog_wm
static int ev_get(struct wm_event* e) {
    static int turn;
    if (ev_n) { *e = ev[ev_head]; ev_head = (ev_head + 1) % ev_max; ev_n--; return 1; }
    for (int i = 0; i < PROG_MAX; i++) {              // new pictures last, and only once each
        int t = (turn + i) % PROG_MAX;
        if (!cl[t].paint) continue;
        cl[t].paint = 0;
        turn = t + 1;
        memset(e, 0, sizeof *e);
        e->type = WM_PAINT; e->win = t;
        return 1;
    }
    return 0;
}
static int draw(const struct wm_draw* u) {
    struct wm_draw d = *u;
    if (d.win < 0 || d.win >= PROG_MAX || !cl[d.win].px || d.w < 1 || d.h < 1 || d.w > 4096 || d.h > 4096) return -1;
    uint32_t* to = prog_mem((uint32_t)d.px, (uint32_t)d.w * (uint32_t)d.h * 4);
    if (!to || d.x < -8192 || d.y < -8192 || d.x > 8192 || d.y > 8192) return -1;
    int w = cl[d.win].w, h = cl[d.win].h;
    int x0 = d.left > 0 ? d.left : 0, y0 = d.top > 0 ? d.top : 0, x1 = d.right < d.w ? d.right : d.w, y1 = d.bottom < d.h ? d.bottom : d.h;
    if (x0 < d.x) x0 = d.x;
    if (y0 < d.y) y0 = d.y;
    if (x1 > d.x + w) x1 = d.x + w;
    if (y1 > d.y + h) y1 = d.y + h;
    for (int y = y0; y < y1 && x0 < x1; y++) memcpy(to + y * d.w + x0, cl[d.win].px + (y - d.y) * w + (x0 - d.x), (uint32_t)(x1 - x0) * 4);
    return 0;
}
int wm_syscall(uint32_t n, uint32_t a, uint32_t b, uint32_t c) {
    int win = a < PROG_MAX && cl[a].own;
    switch (n) {
        case SYS_WM_SCREEN: {
            int *w = prog_mem(a, 4), *h = prog_mem(b, 4);
            if (!w || !h) return -1;
            *w = gfx_w; *h = gfx_h;
            return 0;
        }
        case SYS_WM_SHOW: {
            const uint32_t* px = prog_mem(a, (uint32_t)gfx_w * (uint32_t)gfx_h * 4);
            int x = (int)(b & 0xFFFF), y = (int)(b >> 16), w = (int)(c & 0xFFFF), h = (int)(c >> 16);
            if (!px || x >= gfx_w || y >= gfx_h) return -1;
            if (w > gfx_w - x) w = gfx_w - x;
            if (h > gfx_h - y) h = gfx_h - y;
            gfx_blit(x, y, w, h, px + y * gfx_w + x, gfx_w);
            gfx_present(x, y, w, h);
            return 0;
        }
        case SYS_WM_EVENT: {
            struct wm_event* e = prog_mem(a, sizeof *e);
            if (!e) return -1;
            uint32_t from = pit_ticks, wait = b > 60000 ? 60000 / (1000 / PIT_HZ) : (b + 1000 / PIT_HZ - 1) / (1000 / PIT_HZ);
            while (!ev_get(e)) { if (pit_ticks - from >= wait) return 0; prog_wait(); }
            return 1;
        }
        case SYS_WM_RUN: {
            const char* s = prog_str(a), *err;
            if (!s) return -1;
            char name[64]; int l = 0;
            while (*s == ' ') s++;
            while (*s && *s != ' ' && l < 63) name[l++] = *s++;
            name[l] = 0;
            struct FSNode* f = l ? prog_find(name) : 0;
            int t = f ? prog_start(f, name, s, 1, &err) : -1;
            if (t >= 0) { memset(&cl[t], 0, sizeof cl[t]); cl[t].own = 1; cl[t].mb = -1; }
            return t;
        }
        case SYS_WM_DRAW: { const struct wm_draw* d = prog_mem(a, sizeof *d); return d ? draw(d) : -1; }
        case SYS_WM_SENDKEY: if (!win) return -1; prog_key((int)a, (int)b); return 0;
        case SYS_WM_POINT: if (!win) return -1; cl[a].mx = (int)(b & 0xFFFF); cl[a].my = (int)(b >> 16); cl[a].mb = (int)c < 0 ? -1 : (int)(c & 3); return 0;
        case SYS_WM_KILL: if (!win) return -1; prog_kill((int)a); return 0;
        default: return -1;
    }
}

// ---- the session: input in, everybody gets a turn, until the window manager ends (or f10)
void wm_host(struct FSNode* f, const char* name, const char* args, int w, int h, int speed) {
    const char* err;
    char buf[160];
    prog_gui = &host;
    ev_head = ev_n = said_n = 0;
    memset(cl, 0, sizeof cl);
    int me = prog_start(f, name, args, 1, &err);
    if (me < 0) { print(name); print(": "); print(err); print("\n"); prog_gui = 0; return; }
    if (!gfx_open(w, h)) { prog_kill(me); prog_result(me, buf); prog_gui = 0; print("wm: could not start the gui (see `wm` alone for what it needs)\n"); return; }
    prog_wm = me;
    gfx_clip_reset();
    gfx_fill(0, 0, gfx_w, gfx_h, 0);
    gfx_present(0, 0, gfx_w, gfx_h);
    cursor_enable(0);
    input_open();
    int mx = gfx_w / 2, my = gfx_h / 2, fx = 0, fy = 0, btn = 0, quit = 0;
    uint32_t saved = pit_ticks;
    gfx_cursor(mx, my, cur_arrow);
    while (!quit && prog_slice(me)) {
        int k, idle = prog_waiting(me);
        while ((k = input_key()) != 0) {
            if (k == wk_f(10)) { quit = 1; continue; }
            struct wm_event* e = ev_put(WM_KEY, -1);
            if (e) e->a = k;
        }
        struct mouse_evt m;
        while (input_mouse(&m)) {
            fx += m.dx * speed; fy += m.dy * speed;   // speed is in half pixels per count, as in wm.c
            mx += fx / 2; my += fy / 2; fx %= 2; fy %= 2;
            mx = mx < 0 ? 0 : mx >= gfx_w ? gfx_w - 1 : mx;
            my = my < 0 ? 0 : my >= gfx_h ? gfx_h - 1 : my;
            gfx_cursor(mx, my, cur_arrow);
            struct wm_event* e = ev_n ? &ev[(ev_head + ev_n - 1) % ev_max] : 0;   // plain movement: the last place is enough
            if (!e || e->type != WM_MOUSE || m.dz || m.buttons != btn) e = ev_put(WM_MOUSE, -1);
            btn = m.buttons;
            if (e) { e->a = mx; e->b = my; e->c = btn; e->d += m.dz; }
        }
        for (int t = 0; t < PROG_MAX; t++) {
            if (!cl[t].own) continue;
            if (prog_slice(t)) { idle &= prog_waiting(t); continue; }
            if (ev_n == ev_max) continue;             // later: its end must not get lost
            struct wm_event* e = ev_put(WM_END, t);
            const char* r = prog_result(t, buf);
            if (r) ev_text(e, r);
            memset(&cl[t], 0, sizeof cl[t]);
        }
        for (int t = 0; t < PROG_MAX; t++) if (cl[t].paint) idle = 0;
        if (pit_ticks - saved >= 5 * PIT_HZ) { saved = pit_ticks; kfs_save(0); }   // like the desktop: only if something changed
        if (idle && !ev_n && !usb_has_mouse()) __asm__ volatile("hlt");
    }
    for (int t = 0; t < PROG_MAX; t++) if (cl[t].own) { prog_kill(t); prog_result(t, buf); cl[t].own = 0; }
    prog_kill(me);
    const char* r = prog_result(me, buf);
    prog_wm = -1;
    prog_gui = 0;
    input_close();
    gfx_close();
    cursor_enable(1);
    kbd_reset_state();
    clear_screen();
    said[said_n] = 0;
    print(said);
    if (r) { print(name); print(": "); print(r); print("\n"); }
}
