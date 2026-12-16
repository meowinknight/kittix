// wmhost.c - the session a window manager runs in. the kernel has no desktop of its own: `wm` runs the program
// /usr/bin/desktop (the package desktop), `wm <name>` any other. it runs in ring 3 like every program, gets what
// happens as events and draws the screen through the SYS_WM_ calls (syscalls.h, programs/kittix_wm.h); wmcalls.c
// has the calls about everything that isn't the screen or a window. the kernel keeps the display, the pointer and
// the programs, so a window manager that crashes or hangs (f10) only ends its own session.
#include "kernel.h"
#include "gfx.h"
#include "input.h"
#include "prog.h"
#include "wmhost.h"

enum { ev_max = 128, ev_keep = 32 };                  // ev_keep: room text leaves free for keys and the rest
int wm_mouse, wm_phone;
static int mx, my, btn, shape, speed, accel;                 // the pointer
static struct wm_event ev[ev_max];
static int ev_head, ev_n;
static struct { int own, w, h, paint, ended, mx, my, mb; const uint32_t* px; } cl[PROG_MAX];   // the programs it started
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
    for (int t = 0; t < PROG_MAX; t++) {              // ends after everything else it did. only now its number is free again
        if (!cl[t].ended) continue;
        char buf[160];
        memset(e, 0, sizeof *e);
        e->type = WM_END; e->win = t;
        const char* r = prog_result(t, buf);
        if (r) ev_text(e, r);
        memset(&cl[t], 0, sizeof cl[t]);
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
            gfx_put(x, y, w, h, px);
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
            if (!s || !wm_logged) return -1;
            char name[64]; int l = 0;
            while (*s == ' ') s++;
            while (*s && *s != ' ' && l < 63) name[l++] = *s++;
            name[l] = 0;
            if (is_command(name)) return -2;          // SYS_WM_SHELL does those
            struct FSNode* f = l ? prog_find(name) : 0;
            int t = f ? prog_start(f, name, s, 1, &err) : -1;
            if (f && t < 0) return -3;
            if (t >= 0) { memset(&cl[t], 0, sizeof cl[t]); cl[t].own = 1; cl[t].mb = -1; }
            return t;
        }
        case SYS_WM_DRAW: { const struct wm_draw* d = prog_mem(a, sizeof *d); return d ? draw(d) : -1; }
        case SYS_WM_SENDKEY: if (!win) return -1; prog_key((int)a, (int)b); return 0;
        case SYS_WM_POINT: if (!win) return -1; cl[a].mx = (int)(b & 0xFFFF); cl[a].my = (int)(b >> 16); cl[a].mb = (int)c < 0 ? -1 : (int)(c & 3); return 0;
        case SYS_WM_KILL: if (!win) return -1; prog_kill((int)a); return 0;
        case SYS_WM_JOB: {
            uint32_t* got = prog_mem(a, 4), g;
            if (!got) return -1;
            if (wm_job(&g)) prog_wait();
            int on = wm_job(&g);
            *got = g;
            return on;
        }
        default: return -1;
    }
}

// the screen for the phone: 32x32 tiles that changed since the last call (all of them when full),
// each as tile x, tile y (u16) and runs of { count - 1 (u8), rgb565 (u16) }. header: width, height (u16), tile size (u8)
// shortcut: one phone at a time; a second one would take the first one's updates
enum { rm_tile = 32, rm_max = 1 << 20 };
static int rm_w, rm_h;
static int remote_frame_make(const uint8_t** out, int full) {
    uint16_t* rm_prev = (uint16_t*)rm_mem;            // in ram past the kernel: too big for its bss
    uint8_t* rm_out = (uint8_t*)rm_mem + gfx_max_w * gfx_max_h * 2;
    if (!rm_mem) { *out = (const uint8_t*)""; return 0; }
    if (full && rm_w) wm_phone++;
    const uint32_t* bb = gfx_back();
    int W = gfx_w, H = gfx_h, n = 5;
    if (W != rm_w || H != rm_h) { full = 1; rm_w = W; rm_h = H; }
    rm_out[0] = (uint8_t)W; rm_out[1] = (uint8_t)(W >> 8); rm_out[2] = (uint8_t)H; rm_out[3] = (uint8_t)(H >> 8); rm_out[4] = rm_tile;
    for (int ty = 0; ty * rm_tile < H; ty++)
        for (int tx = 0; tx * rm_tile < W; tx++) {
            int x0 = tx * rm_tile, y0 = ty * rm_tile, tw = W - x0 < rm_tile ? W - x0 : rm_tile, th = H - y0 < rm_tile ? H - y0 : rm_tile;
            int same = !full;
            for (int y = 0; y < th && same; y++)
                for (int x = 0; x < tw; x++) {
                    uint32_t c = bb[(y0 + y) * W + x0 + x];
                    if (rm_prev[(y0 + y) * W + x0 + x] != (uint16_t)((c >> 8 & 0xF800) | (c >> 5 & 0x07E0) | (c >> 3 & 0x1F))) { same = 0; break; }
                }
            if (same) continue;
            if (n + 4 + rm_tile * rm_tile * 3 > rm_max) { *out = rm_out; return n; }   // full: the rest goes next time
            rm_out[n++] = (uint8_t)tx; rm_out[n++] = (uint8_t)(tx >> 8); rm_out[n++] = (uint8_t)ty; rm_out[n++] = (uint8_t)(ty >> 8);
            int run = -1; uint16_t cur = 0;
            for (int y = 0; y < th; y++)
                for (int x = 0; x < tw; x++) {
                    uint32_t c = bb[(y0 + y) * W + x0 + x];
                    uint16_t v = (uint16_t)((c >> 8 & 0xF800) | (c >> 5 & 0x07E0) | (c >> 3 & 0x1F));
                    rm_prev[(y0 + y) * W + x0 + x] = v;
                    if (run >= 0 && v == cur && run < 255) { run++; continue; }
                    if (run >= 0) { rm_out[n++] = (uint8_t)run; rm_out[n++] = (uint8_t)cur; rm_out[n++] = (uint8_t)(cur >> 8); }
                    cur = v; run = 0;
                }
            rm_out[n++] = (uint8_t)run; rm_out[n++] = (uint8_t)cur; rm_out[n++] = (uint8_t)(cur >> 8);
        }
    *out = rm_out;
    return n;
}
int wm_mode(int w, int h) {
    if (!gfx_set_mode(w, h)) return 0;
    mx = mx < gfx_w ? mx : gfx_w - 1; my = my < gfx_h ? my : gfx_h - 1;
    gfx_cursor(mx, my, shape);
    return 1;
}
void wm_pointer(int s, int sp, int ac) {
    if (ac == 1 || ac == 2) accel = ac - 1;
    if (sp >= 1 && sp <= 10) speed = sp;
    if (s >= 0 && s < cur_shapes && s != shape) gfx_cursor(mx, my, shape = s);
}
static void pointer_to(int x, int y, int buttons, int wheel) {
    mx = x < 0 ? 0 : x >= gfx_w ? gfx_w - 1 : x;
    my = y < 0 ? 0 : y >= gfx_h ? gfx_h - 1 : y;
    gfx_cursor(mx, my, shape);
    struct wm_event* e = ev_n ? &ev[(ev_head + ev_n - 1) % ev_max] : 0;   // plain movement: the last place is enough
    if (!e || e->type != WM_MOUSE || wheel || buttons != btn) e = ev_put(WM_MOUSE, -1);
    btn = buttons;
    if (e) { e->a = mx; e->b = my; e->c = btn | input_mods(); e->d += wheel; }
}

// ---- the session: input in, everybody gets a turn, until the window manager ends (or f10)
static void host_run(struct FSNode* f, const char* name, const char* args, int w, int h) {
    const char* err;
    char buf[160];
    prog_gui = &host;
    ev_head = ev_n = said_n = 0;
    memset(cl, 0, sizeof cl);
    int me = prog_start(f, name, args, 1, &err);
    if (me < 0) { print(name); print(": "); print(err); print("\n"); prog_gui = 0; return; }
    if (!gfx_open(w, h)) {
        prog_kill(me); prog_result(me, buf); prog_gui = 0;
        print("wm: could not start the gui at "); print_uint((uint32_t)w); print("x"); print_uint((uint32_t)h); print(".\n"
              "it needs a bochs-vbe display (qemu -vga std, bochs, virtualbox) or, on real hardware,\n"
              "a vesa bios offering that size in 32-bit colour (boot in bios/csm mode, not uefi).\n"
              "640x480 up to 1920x1080 are accepted; try wm 1024x768 or wm 800x600. see README.md.\n");
        return;
    }
    prog_wm_start(me);
    wm_calls_open();
    cursor_enable(0);
    wm_mouse = input_open(); wm_phone = 0; rm_w = 0;
    remote_frame = remote_frame_make;
    mx = gfx_w / 2; my = gfx_h / 2; btn = 0; shape = cur_arrow;
    int fx = 0, fy = 0, quit = 0;
    uint32_t saved = pit_ticks;
    gfx_cursor(mx, my, shape);
    while (!quit && prog_slice(me)) {
        int k, idle = prog_waiting(me) && !prog_req[0];
        wm_service();
        wm_job_run();
        idle &= !wm_fetch_poll();
        idle &= !net_serve();                         // the phone remote, if `remote` is on
        while ((k = input_key()) != 0) {
            if (k == wk_f(10)) { quit = 1; continue; }
            struct wm_event* e = ev_put(WM_KEY, -1);
            if (e) e->a = k;
        }
        struct mouse_evt m;
        while (input_mouse(&m)) {
            int far = (m.dx < 0 ? -m.dx : m.dx) + (m.dy < 0 ? -m.dy : m.dy), up = accel && far > 4 ? far - 4 : 0;
            if (up > 16) up = 16;                     // acceleration: slow moves stay exact, fast ones go up to 3 times as far
            fx += m.dx * speed * (8 + up) / 8; fy += m.dy * speed * (8 + up) / 8;   // speed is in half pixels per count
            pointer_to(mx + fx / 2, my + fy / 2, m.buttons, m.dz);
            fx %= 2; fy %= 2;
        }
        int rx, ry, rb, rk;                           // taps and keys from the phone
        while (remote_event(&rx, &ry, &rb, &rk)) {
            if (rk == wk_f(10)) quit = 1;
            else if (rk) { struct wm_event* e = ev_put(WM_KEY, -1); if (e) e->a = rk; }
            else pointer_to(rx, ry, rb, 0);
        }
        for (int t = 0; t < PROG_MAX; t++) {
            if (!cl[t].own) continue;
            if (!cl[t].ended && prog_slice(t)) idle &= prog_waiting(t);
            else { cl[t].ended = 1; idle = 0; }
            if (cl[t].paint) idle = 0;
        }
        if (pit_ticks - saved >= 5 * PIT_HZ) { saved = pit_ticks; if (wm_logged) kfs_save(0); }   // writes only if something changed
        // ps/2 interrupts wake hlt; usb is polled, so with a usb mouse keep looping or it only moves every 10 ms tick
        if (idle && !ev_n && !usb_has_mouse()) __asm__ volatile("hlt");
    }
    wm_calls_close();
    for (int t = 0; t < PROG_MAX; t++) if (cl[t].own) { prog_kill(t); prog_result(t, buf); cl[t].own = 0; }
    prog_kill(me);
    const char* r = prog_result(me, buf);
    prog_wm = -1;
    prog_gui = 0;
    remote_frame = 0;
    input_close();
    gfx_close();
    cursor_enable(1);
    kbd_reset_state();
    clear_screen();
    said[said_n] = 0;
    print(said);
    if (r) { print(name); print(": "); print(r); print("\n"); }
}

// ---- starting one. /etc/wm.conf, which the desktop writes: "mouse_speed=4\nwidth=1024\nheight=768\n"
static int conf_get(const char* d, const char* key, int lo, int hi, int def) {
    for (const char* l = d; *l; ) {
        int k = 0, v = 0;
        while (key[k] && l[k] == key[k]) k++;
        if (!key[k] && l[k] == '=') {
            for (const char* c = l + k + 1; *c >= '0' && *c <= '9' && v < 100000; c++) v = v * 10 + (*c - '0');
            return v >= lo && v <= hi ? v : def;
        }
        while (*l && *l != '\n') l++;
        if (*l) l++;
    }
    return def;
}
static void start(struct FSNode* f, const char* name, const char* args, int w, int h) {
    struct FSNode* c = vfs_lookup("/etc/wm.conf");
    const char* d = c && !c->is_dir ? c->data : "";
    speed = conf_get(d, "mouse_speed", 1, 10, 4);
    accel = conf_get(d, "mouse_accel", 0, 1, 0);
    if (!w) { w = conf_get(d, "width", 640, 4096, 1024); h = conf_get(d, "height", 480, 4096, 768); }
    host_run(f, name, args, w, h);
}
// parses "1920x1080"
static int parse_res(const char* s, int* w, int* h) {
    int v[2] = { 0, 0 }, n = 0, i = 0;
    for (; *s; s++) {
        if (*s >= '0' && *s <= '9' && n < 5) { v[i] = v[i] * 10 + (*s - '0'); n++; }
        else if ((*s == 'x' || *s == 'X') && n && !i) { i = 1; n = 0; }
        else return 0;
    }
    *w = v[0]; *h = v[1];
    return i && n;
}
int wm_boot(void) {
    struct FSNode* f = prog_find("desktop");
    wm_logged = 0;
    if (f) start(f, "desktop", "", 0, 0);
    return wm_logged;
}
void cmd_wm(const char* args) {
    if (prog_wm >= 0) { print("wm: already running\n"); return; }
    if (redir_active || g_stdin_data) { print("wm: cannot be used in a pipe or redirect\n"); return; }
    char name[64]; int n = 0, w = 0, h = 0;
    while (args[n] && args[n] != ' ' && n < 63) { name[n] = args[n]; n++; }
    name[n] = 0;
    if (!n || parse_res(name, &w, &h)) strcpy(name, "desktop");
    struct FSNode* f = prog_find(name);
    wm_logged = 1;                                    // whoever types this already is
    if (f) { start(f, name, w ? "" : args + n, w, h); return; }
    if (!strcmp(name, "desktop")) print("no desktop is installed: sudo pkg refresh, sudo pkg install desktop\n");
    else print("usage: wm [WIDTHxHEIGHT]    the desktop, e.g. wm 1920x1080 (default: the last size used, 1024x768 at first)\n"
               "       wm <program>         another window manager, e.g. wm tile (sudo pkg install tile)\n");
}
