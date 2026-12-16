// wm.c - the kittix window manager (pixel graphics + mouse): a dark, modern xfce-style desktop.
//
// screen layout (any size from 800x600 up to 1920x1080, chosen at startup or in the control center):
//   top    30px   panel: applications menu (the cat), one button per window, desktop switcher, clock, user
//   middle        desktop: teal wallpaper with the kittix cat, launcher icons on the left, the windows
//   bottom 56px   dock: show desktop and the main programs, centred over the wallpaper
//
// how a frame is drawn: everything is painted back-to-front into gfx.c's back
// buffer, clipped to a "dirty rectangle" (the part of the screen that changed),
// and then only that rectangle is copied to the screen. moving the mouse alone
// never repaints anything: the cursor is a separate sprite (see gfx_cursor).
//
// windows keep a grid of character cells (char + colour) for terminals and the
// notepad, so the shell's text output can be captured through print_hook and
// drawn with the 8x16 bitmap font. the control center draws itself with pixels.
#include "gfx.h"
#include "jpeg.h"
#include "js.h"
#include "png.h"
#include "input.h"
#include "kernel.h"
#include "prog.h"
#include "cat_logo.h"

// ---------------------------------------------------------------- layout
enum {
    taskbar_h = 30,            // the top panel
    panel_h = 56,              // the strip the dock floats in
    desk_y = taskbar_h,

    win_border = 4,            // frame thickness around a window
    title_h = 24,
    win_max = 8,
    win_desks = 4,
    gw = 240, gh = 64,         // biggest character grid a window can have (a maximized 1080p terminal)
    win_min_w = 240, win_min_h = 140,
    note_bar_h = 24,           // notepad status bar

    win_term = 1, win_info = 2, win_note = 3, win_files = 4, win_web = 5, win_snake = 6, win_mines = 7, win_app = 8, win_photos = 9, win_calc = 10, win_tasks = 11, win_pkgs = 12, win_hex = 13, win_ide = 14,

    // title bar buttons (right side): close, maximize, minimize
    btn_w = 18, btn_h = 16,

    // top panel geometry
    apps_w = 140,              // the applications button at the left
    pg_w = 28, pg_h = 18,      // one box of the desktop switcher
    // dock
    dock_items = 6, dock_pitch = 44, dock_sep = 10, dock_h = 44,

    // desktop icons
    icon_x = 44, icon_y0 = desk_y + 20, icon_pitch = 100,
    desk_icons = 8,            // on the desktop (the taskbar has no room for the browser and games)

    cc_pages = 5,
    cc_side_w = 160
};

// these depend on the screen size, which can change while the desktop is running
#define desk_h   (gfx_h - taskbar_h - panel_h)
#define panel_y  (gfx_h - panel_h)

// ---------------------------------------------------------------- colours
enum {
    col_desk_top = 0x07506A, col_desk_bot = 0x032634,
    col_face = 0xE6E7E8, col_hi = 0xFFFFFF, col_hi2 = 0xF4F4F5,
    col_lo = 0x9A9C9E, col_dk = 0x4A4C4E, col_gold = 0xFFD60C,
    col_black = 0x000000, col_white = 0xFFFFFF, col_text_dim = 0x5A5C5E,
    col_sel = 0x2A6CC4, col_blue = 0x3584E4, col_green = 0x50D050,
    // the dark parts: panel, dock, menu, window frames
    col_bar = 0x2B2B2B, col_bar_hi = 0x4A4A4A, col_bar_line = 0x1A1A1A, col_bar_text = 0xE8E8E8,
    col_bar_dim = 0x9A9A9A, col_accent = 0x3584E4, col_frame = 0x333333, col_frame_off = 0x262626
};

// colours for character cells: attribute byte = (background << 4) | foreground
static const uint32_t cell_pal[16] = {
    0x000000, 0x4682B4, 0xFFFFFF, 0x707478, 0xC03030, 0xFFD60C, 0x39AE9B, 0xD4D8DC,
    0x2E8B3C, 0x50D050, 0x50E0E0, 0x5C9CE0, 0xFF5050, 0xE070E0, 0xFFD60C, 0xFFFFFF
};
#define attr(fg, bg) ((uint8_t)(((bg) << 4) | (fg)))
enum { c_black = 0, c_desk = 1, c_white = 2, c_dgray = 3, c_gray = 7 };

// ---------------------------------------------------------------- state
struct Win {
    int used, type, desk, minimized;
    int x, y, w, h;               // outer rectangle in pixels, border included
    int sx, sy, sw, sh;           // saved geometry while maximized
    int maxed;
    char title[32];
    uint16_t cells[gw * gh];      // text grid: char | attr << 8
    int cx, cy;                   // text cursor (cell coordinates)
    char line[128];               // terminal: the line being typed
    int len;
    int hist_idx;
    char* text;                   // notepad text: grows as you type (note_room), kept for the slot's next notepad
    int tlen;
    int tcap;
    struct FSNode* fnode;         // notepad: the file it edits (0 = the default note.txt)
    uint32_t fnode_gen;
    int page;                     // control center: selected page
    // file manager
    struct FSNode* dir;           // folder being shown
    uint32_t dir_gen;
    struct FSNode* sel;           // selected item (0 = none)
    uint32_t sel_gen;
    int scroll;                   // pixels scrolled down in the item pane
    int fview;                    // 0 = icons, 1 = list
    int prompt;                   // 0 none, else one of the pm_* modes (typing a name / confirming)
    char pbuf[32];
    int plen;
    char msg[56];                 // one-line message for the status bar
};

static struct Win wins[win_max];
static void draw_web(struct Win* w);   // the web browser, further down
static void draw_snake(struct Win* w);  // the games, further down
static void draw_photos(struct Win* w); // photos, further down
static void photos_open(void);
static void photos_press(struct Win* w);
static void photos_key(struct Win* w, int k);
static int  photos_poll(void);
static int  wall_photo_make(void);
static char wall_photo[64];             // wm.conf: the picture used as wallpaper ("" = the cat)
static void draw_calc(struct Win* w);   // calculator and task manager, further down
static void calc_press(struct Win* w);
static void calc_key(int k);
static void draw_tasks(struct Win* w);
static void tasks_press(struct Win* w);
static void draw_pkgs(struct Win* w);   // package manager, further down
static void pkgs_press(struct Win* w);
static void pkgs_load(void);
static void pkgs_key(struct Win* w, int k);
static void draw_hex(struct Win* w);    // hex viewer and ide, further down
static void hex_press(struct Win* w);
static void hex_key(struct Win* w, int k);
static void hex_open(struct FSNode* f);
static void draw_ide(struct Win* w);
static void ide_init(void);
static void ide_press(struct Win* w);
static void ide_key(struct Win* w, int k);
static void ide_open(struct FSNode* f);
static void ide_put(const char* s, int n);
static void ide_built(struct Win* w, const char* r);
static void notify(const char* msg);    // desktop extras (snapping, alt+tab, calendar, right-click menu), further down
static void extras_draw(void);
static int  extras_press(void);
static int  extras_key(int k);
static void extras_tick(void);
static void snap_preview(void);
static void draw_mines(struct Win* w);
enum { sn_w = 28, sn_h = 20, mn_n = 16, mn_cell = 22 };   // game board sizes (wm_new sizes the windows)
static void sn_reset(void);
static void mn_reset(void);
static void web_init(struct Win* w);
static int wm_order[win_max];     // back-to-front; the last one on this desktop has focus
static int wm_count = 0;
static int wm_cur = 0;            // current virtual desktop
static int wm_mode = 0;           // keyboard-only mode: 0 normal, 1 moving, 2 resizing
static int wm_menu = 0;           // applications menu open
static int wm_menu_sel = -1;
static int wm_quit = 0;
static uint32_t wm_serial = 0;
static char wm_cpu[49];
static int has_mouse = 0;
static struct Win* g_hook_win = (struct Win*)0;

static const char* const wm_deskname[win_desks] = { "one", "two", "three", "four" };
static const char* const wm_months[12] = {
    "jan", "feb", "mar", "apr", "may", "jun", "jul", "aug", "sep", "oct", "nov", "dec"
};

// mouse
static int mx = 0, my = 0, mbtn = 0;       // pointer starts in the middle of the screen (see cmd_wm)
static int drag = 0;              // 0 none, 1 moving a window, 2 resizing one, 3 dragging a scrollbar
static int drag_slot = -1, drag_dx = 0, drag_dy = 0, drag_edges = 0;
static int drag_ox, drag_oy, drag_ow, drag_oh, drag_mx, drag_my;
static uint32_t last_click_tick = 0;
static int last_click_kind = 0, last_click_id = -1;
static int sel_icon = -1;         // selected desktop icon
static int pref_w = 1024, pref_h = 768;   // resolution for the next start (remembers the last one used)
static int mouse_speed = 4;       // pointer moves speed/2 pixels per mouse count (1..10); saved in /etc/wm.conf
static int frac_x = 0, frac_y = 0;        // leftover half pixels, so slow speeds don't lose movement

// dirty rectangle (what needs repainting)
static int dirty = 0, dirty_x0, dirty_y0, dirty_x1, dirty_y1;

static void inv(int x, int y, int w, int h) {
    if (x < 0) { w += x; x = 0; }
    if (y < 0) { h += y; y = 0; }
    if (x + w > gfx_w) w = gfx_w - x;
    if (y + h > gfx_h) h = gfx_h - y;
    if (w <= 0 || h <= 0) return;
    if (!dirty) {
        dirty = 1; dirty_x0 = x; dirty_y0 = y; dirty_x1 = x + w; dirty_y1 = y + h;
    } else {
        if (x < dirty_x0) dirty_x0 = x;
        if (y < dirty_y0) dirty_y0 = y;
        if (x + w > dirty_x1) dirty_x1 = x + w;
        if (y + h > dirty_y1) dirty_y1 = y + h;
    }
}
static void inv_all(void) { inv(0, 0, gfx_w, gfx_h); }
enum { win_shadow = 22 };                 // how far a window's shadow reaches past its edges
static void inv_win(const struct Win* w) { inv(w->x - win_shadow, w->y - win_shadow, w->w + 2 * win_shadow, w->h + 2 * win_shadow); }

static int in_rect(int px, int py, int x, int y, int w, int h) {
    return px >= x && px < x + w && py >= y && py < y + h;
}

// ---------------------------------------------------------------- tiny string builder
// (the kernel has no snprintf)
static void sb_str(char* b, int* n, const char* s) {
    while (*s && *n < 79) b[(*n)++] = *s++;
    b[*n] = '\0';
}

static void sb_num(char* b, int* n, uint32_t v) {
    char t[12];
    int i = 0;
    if (v == 0) t[i++] = '0';
    while (v > 0) { t[i++] = (char)('0' + v % 10); v /= 10; }
    while (i > 0) {
        char c = t[--i];
        if (*n < 79) b[(*n)++] = c;
    }
    b[*n] = '\0';
}

// ---------------------------------------------------------------- /etc/wm.conf
// "mouse_speed=4\nwidth=1024\nheight=768\n". kittix storage saves it with every other file.
static int conf_get(const char* d, const char* key) {   // -1 when missing
    for (const char* l = d; *l; ) {
        int k = 0;
        while (key[k] && l[k] == key[k]) k++;
        if (!key[k] && l[k] == '=') {
            int v = 0, digits = 0;
            for (const char* c = l + k + 1; *c >= '0' && *c <= '9' && digits < 6; c++, digits++) v = v * 10 + (*c - '0');
            return digits ? v : -1;
        }
        while (*l && *l != '\n') l++;
        if (*l) l++;
    }
    return -1;
}

static void wm_conf_load(void) {
    struct FSNode* f = vfs_lookup("/etc/wm.conf");
    if (!f || f->is_dir) return;
    int sp = conf_get(f->data, "mouse_speed"), w = conf_get(f->data, "width"), h = conf_get(f->data, "height");
    if (sp >= 1 && sp <= 10) mouse_speed = sp;
    if (w >= 640 && w <= 4096 && h >= 480 && h <= 4096) { pref_w = w; pref_h = h; }
    const char* wp = f->data;                         // wallpaper=<picture name>, to the end of the line
    while (*wp && strncmp(wp, "wallpaper=", 10)) { while (*wp && *wp != '\n') wp++; if (*wp) wp++; }
    int k = 0;
    if (*wp) for (wp += 10; *wp && *wp != '\n' && k < 63; ) wall_photo[k++] = *wp++;
    wall_photo[k] = 0;
}

static void sb_num(char* b, int* n, uint32_t v);
static void wm_conf_save(void) {
    struct FSNode* f = vfs_lookup("/etc/wm.conf");
    struct FSNode* etc = vfs_lookup("/etc");
    if (!f && etc && etc->is_dir) f = vfs_mk_child(etc, "wm.conf", 0);
    if (!f || f->is_dir || !vfs_reserve(f, 256 + (uint32_t)strlen(wall_photo))) return;
    int n = 0;
    f->data[0] = '\0';
    f->size = 0;
    sb_str(f->data, &n, "mouse_speed="); sb_num(f->data, &n, (uint32_t)mouse_speed);
    sb_str(f->data, &n, "\nwidth="); sb_num(f->data, &n, (uint32_t)pref_w);
    sb_str(f->data, &n, "\nheight="); sb_num(f->data, &n, (uint32_t)pref_h);
    sb_str(f->data, &n, "\n");
    if (wall_photo[0]) {                              // longer than sb_str's 80 characters: added by hand
        strcpy(f->data + n, "wallpaper="); n += 10;
        strcpy(f->data + n, wall_photo); n += (int)strlen(wall_photo);
        f->data[n++] = '\n'; f->data[n] = 0;
    }
}

static void sb_num2(char* b, int* n, uint32_t v) {
    if (v < 10) sb_str(b, n, "0");
    sb_num(b, n, v);
}

// ---------------------------------------------------------------- real-time clock (cmos)
static uint8_t cmos_read(uint8_t reg) {
    outb(0x70, reg);
    return inb(0x71);
}

static int bcd2bin(int v) { return (v & 15) + (v >> 4) * 10; }

static void rtc_read(int* hh, int* mm, int* day, int* mon) {
    for (int spin = 0; (cmos_read(0x0A) & 0x80) && spin < 20000; spin++) { }
    uint8_t sb = cmos_read(0x0B);
    int h = cmos_read(0x04), m = cmos_read(0x02), d = cmos_read(0x07), mo = cmos_read(0x08);
    int pm = h & 0x80;
    h &= 0x7F;
    if (!(sb & 4)) { h = bcd2bin(h); m = bcd2bin(m); d = bcd2bin(d); mo = bcd2bin(mo); }
    if (!(sb & 2)) { h %= 12; if (pm) h += 12; }       // 12-hour mode
    if (mo < 1 || mo > 12) mo = 1;
    *hh = h; *mm = m; *day = d; *mon = mo;
}

static char clock_top[16], clock_bot[16];

static void clock_update(void) {
    int hh, mm, dd, mo, n = 0;
    rtc_read(&hh, &mm, &dd, &mo);
    clock_top[0] = '\0';
    sb_num2(clock_top, &n, (uint32_t)hh); sb_str(clock_top, &n, ":"); sb_num2(clock_top, &n, (uint32_t)mm);
    n = 0; clock_bot[0] = '\0';
    sb_str(clock_bot, &n, wm_months[mo - 1]); sb_str(clock_bot, &n, " "); sb_num(clock_bot, &n, (uint32_t)dd);
}

// ---------------------------------------------------------------- window geometry
static int cl_x(const struct Win* w) { return w->x + win_border; }
static int cl_y(const struct Win* w) { return w->y + win_border + title_h; }
static int cl_w(const struct Win* w) { return w->w - 2 * win_border; }
static int cl_h(const struct Win* w) { return w->h - 2 * win_border - title_h; }

static int win_cols(const struct Win* w) {
    int c = cl_w(w) / 8;
    return c > gw ? gw : c;
}

static int win_rows(const struct Win* w) {
    int r = (cl_h(w) - (w->type == win_note ? note_bar_h : 0)) / 16;
    return r > gh ? gh : (r < 1 ? 1 : r);
}

static uint16_t wcell(char c, uint8_t a) {
    return (uint16_t)(uint8_t)c | (uint16_t)((uint16_t)a << 8);
}

// keeps a window fully inside the desktop area
static void clamp_rect(int* x, int* y, int* w, int* h) {
    if (*w > gfx_w) *w = gfx_w;
    if (*h > desk_h) *h = desk_h;
    if (*x + *w > gfx_w) *x = gfx_w - *w;
    if (*y + *h > desk_y + desk_h) *y = desk_y + desk_h - *h;
    if (*x < 0) *x = 0;
    if (*y < desk_y) *y = desk_y;
}

static void wm_clamp(struct Win* w) { clamp_rect(&w->x, &w->y, &w->w, &w->h); }

// the focused window is the top-most visible one on the current desktop
static int wm_focus(void) {
    for (int i = wm_count - 1; i >= 0; i--) {
        struct Win* w = &wins[wm_order[i]];
        if (w->desk == wm_cur && !w->minimized) return wm_order[i];
    }
    return -1;
}

static void wm_raise(int slot) {
    int idx = -1;
    for (int i = 0; i < wm_count; i++) if (wm_order[i] == slot) idx = i;
    if (idx < 0) return;
    for (int i = idx; i < wm_count - 1; i++) wm_order[i] = wm_order[i + 1];
    wm_order[wm_count - 1] = slot;
}

// ---------------------------------------------------------------- terminal windows
static void term_fixscroll(struct Win* w) {
    int rows = win_rows(w);
    while (w->cy >= rows) {
        for (int r = 1; r < rows; r++)
            for (int c = 0; c < gw; c++) w->cells[(r - 1) * gw + c] = w->cells[r * gw + c];
        for (int c = 0; c < gw; c++) w->cells[(rows - 1) * gw + c] = wcell(' ', 0x07);
        w->cy--;
    }
}

static void term_putc(struct Win* w, char c) {
    int cw = win_cols(w);
    if (c == '\r') return;
    if (c == '\n') { w->cx = 0; w->cy++; term_fixscroll(w); return; }
    if (c == '\b') {
        if (w->cx > 0) { w->cx--; w->cells[w->cy * gw + w->cx] = wcell(' ', 0x07); }
        return;
    }
    if (c == '\t') c = ' ';
    if (w->cx >= cw) { w->cx = 0; w->cy++; }
    term_fixscroll(w);
    w->cells[w->cy * gw + w->cx] = wcell(c, 0x07);
    w->cx++;
}

static void wm_hook(char c) { term_putc(g_hook_win, c); }

// erases the last typed character, stepping back over a line wrap
static void term_backspace(struct Win* w) {
    int cw = win_cols(w);
    if (w->cx > cw) w->cx = cw;
    if (w->cx == 0) {
        if (w->cy > 0) { w->cy--; w->cx = cw - 1; }
    } else {
        w->cx--;
    }
    w->cells[w->cy * gw + w->cx] = wcell(' ', 0x07);
}

static void win_clear(struct Win* w, uint8_t a) {
    for (int i = 0; i < gw * gh; i++) w->cells[i] = wcell(' ', a);
}

static void term_prompt(struct Win* w) {
    g_hook_win = w;
    print_hook = wm_hook;
    print("[kittix@");
    print(users[current_user].name);
    print(" ");
    print(vfs_prompt_name());
    print("]$ ");
    print_hook = (void*)0;
    w->len = 0;
    w->line[0] = '\0';
    w->hist_idx = history_count;
}

static void term_set_line(struct Win* w, const char* s) {
    while (w->len > 0) { term_backspace(w); w->len--; }
    while (*s && w->len < 126) {
        w->line[w->len++] = *s;
        term_putc(w, *s);
        s++;
    }
    w->line[w->len] = '\0';
}

// 1 if any pipeline stage starts with a command that needs the real text screen
static int term_blocked(const char* line) {
    const char* p = line;
    while (1) {
        while (*p == ' ') p++;
        if (strncmp(p, "sudo ", 5) == 0) { p += 5; while (*p == ' ') p++; }
        char tok[16];
        int n = 0;
        while (*p && *p != ' ' && *p != '|' && *p != '>' && n < 15) tok[n++] = *p++;
        tok[n] = '\0';
        if (strcmp(tok, "viw") == 0 || strcmp(tok, "su") == 0 ||
            strcmp(tok, "passwd") == 0 || strcmp(tok, "installtod") == 0 || strcmp(tok, "mkkfs") == 0) return 1;
        while (*p && *p != '|') p++;
        if (*p == '\0') return 0;
        p++;
    }
}

static void wm_close(int slot);
static int fx_open = -1;                              // a window that just opened: zoom it in before it's drawn
static void fx_zoom(int slot, int opening);

// programs started from terminal windows run beside the desktop, several at once (src/prog.c).
// per task: the terminal its text goes to, and the window it may open (win_app), whose picture is
// width*height pixels in the program's own memory
static int t_term[PROG_MAX] = { [0 ... PROG_MAX - 1] = -1 }, t_app[PROG_MAX] = { [0 ... PROG_MAX - 1] = -1 };
static int t_w[PROG_MAX], t_h[PROG_MAX];
static const uint32_t* t_px[PROG_MAX];
static void inv_win(const struct Win* w);
static int wm_new(int type);
static int win_at(int px, int py);
static int task_of(int slot) {                        // the task a window belongs to, -1 = none
    for (int t = 0; t < PROG_MAX; t++) if (prog_state(t) && (t_term[t] == slot || t_app[t] == slot)) return t;
    return -1;
}
static void wm_prog_out(int t, const char* s, int n) { struct Win* w = &wins[t_term[t]]; if (w->type == win_ide) ide_put(s, n); else for (int i = 0; i < n; i++) term_putc(w, s[i]); inv_win(w); }
static void wm_prog_clear(int t) { struct Win* w = &wins[t_term[t]]; win_clear(w, 0x07); w->cx = w->cy = 0; inv_win(w); }
static int wm_app_open(int t, int w, int h, const char* title) {
    if (t_app[t] >= 0) return 0;                      // already has one: keep it
    int s = wm_new(win_app);
    if (s < 0) return -1;
    struct Win* win = &wins[s];
    t_app[t] = s; t_w[t] = w; t_h[t] = h; t_px[t] = 0;
    win->w = w + 2 * win_border; win->h = h + 2 * win_border + title_h;
    int i = 0;
    while (title[i] && i < 31) { win->title[i] = title[i]; i++; }
    win->title[i] = 0;
    wm_clamp(win);
    inv_all();
    return 0;
}
static void wm_app_show(int t, const uint32_t* px) { t_px[t] = px; if (t_app[t] >= 0) inv_win(&wins[t_app[t]]); }
static int wm_app_mouse(int t, int* x, int* y) {
    int s = t_app[t];
    if (s < 0) return -1;
    struct Win* w = &wins[s];
    if (w->minimized || w->desk != wm_cur || win_at(mx, my) != s || !in_rect(mx, my, cl_x(w), cl_y(w), cl_w(w), cl_h(w))) return -1;
    *x = (mx - cl_x(w)) * t_w[t] / cl_w(w);           // the picture is stretched to the window
    *y = (my - cl_y(w)) * t_h[t] / cl_h(w);
    return mbtn & 3;
}
static const struct prog_hooks wm_hooks = { wm_prog_out, wm_prog_clear, wm_app_open, wm_app_show, wm_app_mouse };
static void draw_app(struct Win* w) {
    int t = task_of((int)(w - wins));
    if (t >= 0 && t_px[t]) gfx_image(cl_x(w), cl_y(w), cl_w(w), cl_h(w), t_px[t], t_w[t], t_h[t]);
    else gfx_fill(cl_x(w), cl_y(w), cl_w(w), cl_h(w), 0);
}

// "name args" where name is a program file (and no pipes or redirection): start it.
// 0 = not a program, 1 = started, 2 = couldn't (said why)
static int term_try_prog(struct Win* w, const char* line) {
    for (const char* c = line; *c; c++) if (*c == '|' || *c == '>') return 0;
    char name[64]; int n = 0;
    while (*line == ' ') line++;
    while (*line && *line != ' ' && n < 63) name[n++] = *line++;
    name[n] = 0;
    if (is_command(name)) return 0;                   // built-in commands win, as in the text shell
    struct FSNode* f = prog_find(name);
    if (!f) return 0;
    prog_gui = &wm_hooks;
    const char* err;
    int t = prog_start(f, name, line, 1, &err);
    if (t < 0) { g_hook_win = w; print_hook = wm_hook; print(name); print(": "); print(err); print("\n"); print_hook = (void*)0; return 2; }
    t_term[t] = (int)(w - wins); t_app[t] = -1; t_px[t] = 0;
    return 1;
}

static void term_prompt(struct Win* w);
// runs "name args" in a new terminal: its slot, -1 = too many windows
static int term_launch(const char* e) {
    int s = wm_new(win_term);
    if (s < 0) return -1;
    for (const char* c = e; *c; c++) term_putc(&wins[s], *c);
    term_putc(&wins[s], '\n');
    int r = term_try_prog(&wins[s], e);
    if (r == 0) for (const char* c = "not installed any more\n"; *c; c++) term_putc(&wins[s], *c);
    if (r != 1) term_prompt(&wins[s]);
    return s;
}
// the main loop calls this every round: each program gets a turn; ended ones are cleaned up
static int wm_prog_poll(void) {
    int any = 0;
    for (int t = 0; t < PROG_MAX; t++) {
        if (t_term[t] < 0) continue;
        if (prog_slice(t)) { any = 1; continue; }
        struct Win* w = &wins[t_term[t]];
        char buf[160];
        const char* r = prog_result(t, buf);
        if (w->type == win_ide) { t_term[t] = -1; ide_built(w, r); inv_win(w); continue; }   // cc, building
        g_hook_win = w; print_hook = wm_hook;
        if (r) { print(r); print("\n"); }
        print_hook = (void*)0;
        t_term[t] = -1;
        if (t_app[t] >= 0) { int s = t_app[t]; t_app[t] = -1; wm_close(s); }   // the program's window goes with it
        term_prompt(w);
        inv_win(w);
    }
    return any;
}

static void term_exec(struct Win* w) {
    char buf[256];
    int r;
    int i = 0;
    while (i < w->len) { buf[i] = w->line[i]; i++; }
    buf[i] = '\0';
    term_putc(w, '\n');

    if (buf[0] != '\0') {
        history_add(buf);
        if (strcmp(buf, "exit") == 0) {
            wm_close((int)(w - wins));
            return;
        } else if (strcmp(buf, "clear") == 0) {
            win_clear(w, 0x07);
            w->cx = 0; w->cy = 0;
        } else if (term_blocked(buf)) {
            g_hook_win = w;
            print_hook = wm_hook;
            print("that command needs the full text screen: quit wm with F10 and run it there.\n");
            print_hook = (void*)0;
        } else if ((r = term_try_prog(w, buf)) != 0) {
            if (r == 1) return;                       // the prompt comes back when the program ends
        } else {
            g_hook_win = w;
            print_hook = wm_hook;
            execute_line(buf);
            print_hook = (void*)0;
        }
    }
    term_prompt(w);
}

static void term_key(struct Win* w, int k) {
    if (k == '\n') {
        term_exec(w);
    } else if (k == '\b') {
        if (w->len > 0) { term_backspace(w); w->len--; w->line[w->len] = '\0'; }
    } else if (k == KEY_UP) {
        if (w->hist_idx > 0) { w->hist_idx--; term_set_line(w, cmd_history[w->hist_idx]); }
    } else if (k == KEY_DOWN) {
        if (w->hist_idx < history_count) {
            w->hist_idx++;
            term_set_line(w, w->hist_idx == history_count ? "" : cmd_history[w->hist_idx]);
        }
    } else if (k >= 32 && k < 127 && w->len < 126) {
        w->line[w->len++] = (char)k;
        w->line[w->len] = '\0';
        term_putc(w, (char)k);
    }
}

// ---------------------------------------------------------------- notepad
// lays the text out with wrapping. returns the cursor row/col at the end of the
// text; when draw is set, rows from `skip` on are written into the cell grid.
static void note_layout(struct Win* w, int skip, int draw, int* out_row, int* out_col) {
    int cw = win_cols(w), ch = win_rows(w);
    int row = 0, col = 0;
    for (int i = 0; i < w->tlen; i++) {
        char c = w->text[i];
        if (c == '\n') { row++; col = 0; continue; }
        if (col >= cw) { row++; col = 0; }
        if (draw && row >= skip && row - skip < ch)
            w->cells[(row - skip) * gw + col] = wcell(c, attr(c_black, c_white));
        col++;
    }
    if (col >= cw) { row++; col = 0; }
    *out_row = row;
    *out_col = col;
}

static void note_render(struct Win* w) {
    int ch = win_rows(w);
    int row, col;
    win_clear(w, attr(c_black, c_white));
    note_layout(w, 0, 0, &row, &col);
    int skip = (row + 1 > ch) ? row + 1 - ch : 0;
    note_layout(w, skip, 1, &row, &col);
    w->cx = col;
    w->cy = row - skip;
}

static char note_none[1];
static void note_retitle(struct Win* w, const char* suffix);
// room for n characters (and the 0) in the notepad's text. 0 = out of memory
static int note_room(struct Win* w, int n) {
    if (n < w->tcap) return 1;
    int c = w->tcap * 2 > n + 1 ? w->tcap * 2 : n + 1;
    if (c < 4096) c = 4096;
    char* t = (char*)kmalloc((size_t)c);
    if (!t) return 0;
    if (w->tcap) { memcpy(t, w->text, (uint32_t)w->tlen + 1); kfree(w->text); }
    w->text = t; w->tcap = c;
    return 1;
}
static void note_load(struct Win* w, const struct FSNode* f) {
    int n = (int)strlen(f->data);
    if (!note_room(w, n)) { note_retitle(w, " (too big for memory)"); n = 0; }
    if (w->tcap) { memcpy(w->text, f->data, (uint32_t)n); w->text[n] = '\0'; }
    w->tlen = n;
}

// the file a notepad window saves to, or 0 if it was deleted behind its back.
// (a notepad opened from the file manager edits that file; a plain one edits note.txt)
static int note_has_file(const struct Win* w) { return w->fnode != (void*)0 && w->fnode->gen == w->fnode_gen; }

static void note_retitle(struct Win* w, const char* suffix) {
    char b[80];
    int n = 0;
    b[0] = '\0';
    sb_str(b, &n, "notepad");
    if (note_has_file(w)) { sb_str(b, &n, " - "); sb_str(b, &n, w->fnode->name); }
    sb_str(b, &n, suffix);
    b[31] = '\0';
    strcpy(w->title, b);
}

static void note_save(struct Win* w) {
    struct FSNode* f;
    if (w->fnode != (void*)0) {
        if (!note_has_file(w)) { note_retitle(w, " (file was deleted)"); return; }
        f = w->fnode;
    } else {
        f = find_node("~/note.txt");
        if (f == (void*)0) { vfs_touch("~/note.txt"); f = find_node("~/note.txt"); }
    }
    if (f == (void*)0 || f->is_dir) return;
    if (!vfs_can_write(f)) { note_retitle(w, " (permission denied)"); return; }
    if (!vfs_write(f, w->text, (uint32_t)w->tlen)) { note_retitle(w, " (out of memory: not saved)"); return; }
    f->size = 0;
    note_retitle(w, w->fnode ? " (saved)" : " (saved: ~/note.txt)");
}

static void note_key(struct Win* w, int k) {
    note_retitle(w, "");
    if (k == wk_ctrl_s) {
        note_save(w);
    } else if (k == '\n') {
        if (note_room(w, w->tlen + 1)) w->text[w->tlen++] = '\n';
    } else if (k == '\b') {
        if (w->tlen > 0) w->tlen--;
    } else if (k >= 32 && k < 127) {
        if (note_room(w, w->tlen + 1)) w->text[w->tlen++] = (char)k;
    }
    w->text[w->tlen] = '\0';
}

static void note_button_rect(const struct Win* w, int* x, int* y) {
    *x = cl_x(w) + cl_w(w) - 72;
    *y = cl_y(w) + cl_h(w) - note_bar_h + 3;
}

// ---------------------------------------------------------------- control center
static const char* const cc_names[cc_pages] = { "information", "disks", "windows", "display", "about" };

// resolutions offered on the display page (the card must have enough video memory for them)
static const int res_modes[][2] = { { 800, 600 }, { 1024, 768 }, { 1280, 720 }, { 1280, 1024 }, { 1600, 900 }, { 1920, 1080 } };
#define res_n ((int)(sizeof(res_modes) / sizeof(res_modes[0])))
enum { res_btn_w = 104, res_btn_h = 24, res_btn_pitch = 112, res_cols = 3 };

// top-left of mode button i, in screen coordinates, for a control center window
static void res_btn_pos(const struct Win* w, int i, int* x, int* y) {
    int side = cl_w(w) >= 380 ? cc_side_w : 0;
    *x = cl_x(w) + side + 14 + (i % res_cols) * res_btn_pitch;
    *y = cl_y(w) + 44 + 172 + (i / res_cols) * (res_btn_h + 8);
}

// display page: the mouse speed "-" (i = 0) and "+" (i = 1) buttons
static void spd_btn_pos(const struct Win* w, int i, int* x, int* y) {
    int side = cl_w(w) >= 380 ? cc_side_w : 0;
    *x = cl_x(w) + side + 14 + 120 + i * 84;
    *y = cl_y(w) + 44 + 118;
}

static void info_key(struct Win* w, int k) {
    if (k == KEY_UP && w->page > 0) w->page--;
    else if (k == KEY_DOWN && w->page < cc_pages - 1) w->page++;
}

static void cc_row(int x, int y, const char* label, const char* val) {
    gfx_text(x, y, label, col_text_dim, gfx_none);
    gfx_text(x + 120, y, val, col_black, gfx_none);
}

static void draw_logo(int x, int y) {
    gfx_fill(x, y, 300, 92, 0x383C40);
    gfx_bevel(x, y, 300, 92, col_hi, col_lo);
    gfx_text(x + 16, y + 10, "the", col_white, gfx_none);
    gfx_text_scaled(x + 16, y + 30, "kittix", col_gold, 3);
    gfx_text(x + 16, y + 70, "desktop environment", col_white, gfx_none);
}

static void draw_info(struct Win* w) {
    int ox = cl_x(w), oy = cl_y(w), cw = cl_w(w), ch = cl_h(w);
    int side = cw >= 380 ? cc_side_w : 0;
    int px = ox + side + 14;
    char b[80];
    int n;

    gfx_fill(ox, oy, cw, ch, col_face);
    if (side) {
        gfx_fill(ox, oy, side, ch, col_white);
        gfx_vline(ox + side - 1, oy, ch, col_lo);
        for (int i = 0; i < cc_pages; i++) {
            int iy = oy + 8 + i * 28;
            int on = (i == w->page);
            if (on) gfx_fill(ox + 4, iy, side - 10, 24, col_blue);
            gfx_text(ox + 12, iy + 4, on ? "[-]" : "[+]", on ? col_white : col_text_dim, gfx_none);
            gfx_text(ox + 44, iy + 4, cc_names[i], on ? col_white : col_black, gfx_none);
        }
    }

    gfx_text(px, oy + 10, "kittix control center", col_black, gfx_none);
    gfx_text(px + 1, oy + 10, "kittix control center", col_black, gfx_none);
    gfx_hline(px, oy + 30, cw - side - 28, col_lo);
    gfx_hline(px, oy + 31, cw - side - 28, col_hi);
    int ty = oy + 44;

    if (w->page == 0) {
        uint32_t h, m, s;
        get_uptime_hms(&h, &m, &s);
        n = 0; b[0] = '\0'; sb_str(b, &n, users[current_user].name);
        if (users[current_user].is_superuser) sb_str(b, &n, " (superuser)");
        cc_row(px, ty, "user:", b);
        cc_row(px, ty + 20, "system:", "kittix " KITTIX_VERSION " (i686)");
        cc_row(px, ty + 40, "kernel:", "kittix-kernel");
        cc_row(px, ty + 60, "processor:", wm_cpu);
        n = 0; b[0] = '\0';
        sb_num(b, &n, h); sb_str(b, &n, "h "); sb_num(b, &n, m); sb_str(b, &n, "m ");
        sb_num(b, &n, s); sb_str(b, &n, "s");
        cc_row(px, ty + 80, "uptime:", b);
        n = 0; b[0] = '\0';
        sb_num(b, &n, heap_offset / 1024); sb_str(b, &n, " / ");
        sb_num(b, &n, heap_size / 1024); sb_str(b, &n, " kb");
        cc_row(px, ty + 100, "heap:", b);
        int bw = 200, filled = (int)(((uint32_t)bw * heap_offset) / heap_size);
        gfx_fill(px + 120, ty + 120, bw, 12, col_white);
        gfx_fill(px + 120, ty + 120, filled, 12, col_green);
        gfx_bevel(px + 120, ty + 120, bw, 12, col_lo, col_hi);
        n = 0; b[0] = '\0'; sb_num(b, &n, (uint32_t)ata_device_count); sb_str(b, &n, " ata");
        cc_row(px, ty + 140, "disks:", b);
        n = 0; b[0] = '\0'; sb_num(b, &n, (uint32_t)wm_count);
        cc_row(px, ty + 160, "windows:", b);
        n = 0; b[0] = '\0'; sb_num(b, &n, (uint32_t)gfx_w); sb_str(b, &n, "x"); sb_num(b, &n, (uint32_t)gfx_h);
        sb_str(b, &n, ", 32 bit colour");
        cc_row(px, ty + 180, "display:", b);
    } else if (w->page == 1) {
        if (ata_device_count == 0) gfx_text(px, ty, "no ata disks found.", col_black, gfx_none);
        for (int i = 0; i < ata_device_count; i++) {
            n = 0; b[0] = '\0';
            sb_str(b, &n, ata_devices[i].name); sb_str(b, &n, "  ");
            sb_num(b, &n, ata_devices[i].sectors / 2048); sb_str(b, &n, " mb");
            gfx_text(px, ty + i * 40, b, col_black, gfx_none);
            gfx_text(px + 16, ty + 18 + i * 40, ata_devices[i].model, col_text_dim, gfx_none);
        }
    } else if (w->page == 2) {
        int row = 0;
        for (int i = 0; i < win_max; i++) {
            if (!wins[i].used) continue;
            n = 0; b[0] = '\0';
            sb_num(b, &n, (uint32_t)(i + 1)); sb_str(b, &n, ": "); sb_str(b, &n, wins[i].title);
            gfx_text(px, ty + row * 20, b, col_black, gfx_none);
            gfx_text(px + 230, ty + row * 20, wm_deskname[wins[i].desk], col_text_dim, gfx_none);
            row++;
        }
    } else if (w->page == 3) {
        n = 0; b[0] = '\0'; sb_num(b, &n, (uint32_t)gfx_w); sb_str(b, &n, " x "); sb_num(b, &n, (uint32_t)gfx_h);
        cc_row(px, ty, "resolution:", b);
        cc_row(px, ty + 20, "depth:", "32 bits per pixel");
        cc_row(px, ty + 40, "driver:", "bochs vbe (linear fb)");
        cc_row(px, ty + 60, "mouse:", has_mouse ? "connected" : "not found");
        n = 0; b[0] = '\0';
        sb_num(b, &n, (uint32_t)mx); sb_str(b, &n, ", "); sb_num(b, &n, (uint32_t)my);
        cc_row(px, ty + 80, "pointer:", b);
        n = 0; b[0] = '\0';
        sb_str(b, &n, (mbtn & 1) ? "left " : ""); sb_str(b, &n, (mbtn & 2) ? "right " : "");
        sb_str(b, &n, (mbtn & 4) ? "middle" : ""); if (!mbtn) sb_str(b, &n, "none");
        cc_row(px, ty + 100, "buttons:", b);
        gfx_text(px, ty + 120, "mouse speed:", col_text_dim, gfx_none);
        for (int i = 0; i < 2; i++) {
            int bx, by;
            spd_btn_pos(w, i, &bx, &by);
            gfx_fill(bx, by, 24, 20, col_face);
            gfx_bevel(bx, by, 24, 20, col_hi, col_dk);
            gfx_text(bx + 8, by + 2, i ? "+" : "-", col_black, gfx_none);
        }
        n = 0; b[0] = '\0'; sb_num(b, &n, (uint32_t)mouse_speed);
        { int bx, by; spd_btn_pos(w, 0, &bx, &by); gfx_text(bx + 42 - gfx_text_w(b) / 2, by + 2, b, col_black, gfx_none); }
        gfx_text(px, ty + 150, "change resolution (click one):", col_black, gfx_none);
        for (int i = 0; i < res_n; i++) {
            int bx, by;
            res_btn_pos(w, i, &bx, &by);
            int cur = (res_modes[i][0] == gfx_w && res_modes[i][1] == gfx_h);
            int ok = gfx_mode_ok(res_modes[i][0], res_modes[i][1]);
            char lab[16];
            int ln = 0;
            lab[0] = '\0';
            sb_num(lab, &ln, (uint32_t)res_modes[i][0]); sb_str(lab, &ln, "x"); sb_num(lab, &ln, (uint32_t)res_modes[i][1]);
            gfx_fill(bx, by, res_btn_w, 24, cur ? col_blue : col_face);
            if (cur) gfx_bevel(bx, by, res_btn_w, 24, col_dk, col_hi);
            else     gfx_bevel(bx, by, res_btn_w, 24, col_hi, col_dk);
            gfx_text(bx + (res_btn_w - gfx_text_w(lab)) / 2, by + 4, lab,
                     cur ? col_white : (ok ? col_black : 0x9A9EA2), gfx_none);
        }
    } else {
        draw_logo(px, ty - 6);
        gfx_text(px, ty + 100, "kittix window manager", col_black, gfx_none);
        gfx_text(px, ty + 120, "styled after xfce", col_text_dim, gfx_none);
        gfx_text(px, ty + 150, "drag title bars to move, edges to resize.", col_black, gfx_none);
        gfx_text(px, ty + 170, "double-click a title bar to maximize.", col_black, gfx_none);
    }
}

// ---------------------------------------------------------------- file manager: logic
// a window that browses the in-memory filesystem: a folder tree on the left, the
// folder's contents (icons or a list) on the right, a toolbar on top and a status
// bar below. every window keeps its own current folder (the shell's current_dir is
// left alone). nodes are remembered as (pointer, generation) so a window notices
// when something it was looking at is deleted, e.g. by `rm` in a terminal.
enum {
    fm_tool_h = 32, fm_loc_h = 28, fm_status_h = 22, fm_prompt_h = 30,
    fm_tree_w = 176, fm_sb_w = 16,
    fm_cell_w = 96, fm_cell_h = 80, fm_row_h = 20, fm_head_h = 20, fm_tree_row = 18,
    fm_items_max = 256, fm_tree_max = 96, fm_btns = 8,
    pm_none = 0, pm_newdir = 1, pm_newfile = 2, pm_rename = 3, pm_delete = 4
};

static const char* const fm_btn_label[fm_btns] = { "up", "home", "new dir", "new file", "rename", "delete", "view", "hex" };

static struct FSNode* fm_items[fm_items_max];   // contents of the folder being drawn / clicked
static int fm_items_n = 0;
static struct FSNode* fm_tree[fm_tree_max];     // every folder, depth first, for the tree pane
static int fm_tree_depth[fm_tree_max];
static int fm_tree_n = 0;

static int wm_open_file(struct FSNode* node);
static void wm_set_res(int w, int h);

struct fm_geo {
    int ox, oy, cw, ch;                  // client rectangle
    int tool_y, loc_y, body_y, body_h;
    int tree_w;                          // 0 when the window is too narrow for the tree
    int main_x, main_w;                  // item pane (with its frame)
    int view_x, view_y, view_w, view_h;  // scrolling area inside it (below the list header)
    int cols, cell_w, row_h;
    int content_h, max_scroll;
    int status_y, prompt_y;
};

static void fm_msg(struct Win* w, const char* s) {
    int i = 0;
    while (s[i] && i < 55) { w->msg[i] = s[i]; i++; }
    w->msg[i] = '\0';
}

// folders first, then files, each in creation order (like `ls`)
static void fm_collect(struct FSNode* dir) {
    fm_items_n = 0;
    for (int pass = 0; pass < 2; pass++)
        for (struct FSNode* c = dir->first_child; c != (void*)0 && fm_items_n < fm_items_max; c = c->next_sibling)
            if ((c->is_dir != 0) == (pass == 0)) fm_items[fm_items_n++] = c;
}

static void fm_tree_add(struct FSNode* n, int depth) {
    if (fm_tree_n >= fm_tree_max || depth > 10) return;
    fm_tree[fm_tree_n] = n;
    fm_tree_depth[fm_tree_n] = depth;
    fm_tree_n++;
    for (struct FSNode* c = n->first_child; c != (void*)0; c = c->next_sibling)
        if (c->is_dir) fm_tree_add(c, depth + 1);
}

static void fm_path(const struct FSNode* dir, char* out, int max) {
    const struct FSNode* stack[16];
    int n = 0, o = 0;
    while (dir != root_dir && n < 16) { stack[n++] = dir; dir = dir->parent; }
    out[o++] = '/';
    for (int i = n - 1; i >= 0; i--) {
        for (const char* s = stack[i]->name; *s && o < max - 2; s++) out[o++] = *s;
        if (i > 0 && o < max - 2) out[o++] = '/';
    }
    out[o] = '\0';
}

// makes sure the window's folder and selection still exist
static void fm_validate(struct Win* w) {
    if (w->dir == (void*)0 || w->dir->gen != w->dir_gen) {
        w->dir = root_dir; w->dir_gen = root_dir->gen;
        w->sel = (void*)0; w->scroll = 0; w->prompt = pm_none;
    }
    if (w->sel != (void*)0 && (w->sel->gen != w->sel_gen || w->sel->parent != w->dir)) w->sel = (void*)0;
}

static void fm_goto(struct Win* w, struct FSNode* dir) {
    w->dir = dir; w->dir_gen = dir->gen;
    w->sel = (void*)0; w->scroll = 0; w->prompt = pm_none; w->msg[0] = '\0';
}

static void fm_select(struct Win* w, struct FSNode* n) { w->sel = n; w->sel_gen = n->gen; }

static int fm_sel_index(const struct Win* w) {
    for (int i = 0; i < fm_items_n; i++) if (fm_items[i] == w->sel) return i;
    return -1;
}

static void fm_layout(struct Win* w, struct fm_geo* g) {
    g->ox = cl_x(w); g->oy = cl_y(w); g->cw = cl_w(w); g->ch = cl_h(w);
    g->tool_y = g->oy;
    g->loc_y = g->oy + fm_tool_h;
    g->body_y = g->loc_y + fm_loc_h;
    g->status_y = g->oy + g->ch - fm_status_h;
    g->prompt_y = g->status_y - fm_prompt_h;
    int bottom = w->prompt ? g->prompt_y : g->status_y;
    g->body_h = bottom - g->body_y;
    if (g->body_h < 0) g->body_h = 0;
    g->tree_w = g->cw >= 440 ? fm_tree_w : 0;
    g->main_x = g->ox + g->tree_w;
    g->main_w = g->cw - g->tree_w;
    int head = w->fview ? fm_head_h : 0;
    g->view_x = g->main_x + 2;
    g->view_y = g->body_y + 2 + head;
    g->view_w = g->main_w - 4 - fm_sb_w;
    g->view_h = g->body_h - 4 - head;
    if (g->view_h < 0) g->view_h = 0;
    g->cell_w = w->fview ? g->view_w : fm_cell_w;
    g->row_h = w->fview ? fm_row_h : fm_cell_h;
    g->cols = w->fview ? 1 : g->view_w / fm_cell_w;
    if (g->cols < 1) g->cols = 1;
    int rows = (fm_items_n + g->cols - 1) / g->cols;
    g->content_h = rows * g->row_h;
    g->max_scroll = g->content_h > g->view_h ? g->content_h - g->view_h : 0;
    if (w->scroll > g->max_scroll) w->scroll = g->max_scroll;
    if (w->scroll < 0) w->scroll = 0;
}

// toolbar button i: position and width
static void fm_btn_rect(const struct fm_geo* g, int i, int* x, int* y, int* bw) {
    int bx = g->ox + 6;
    for (int k = 0; k < i; k++) bx += gfx_text_w(fm_btn_label[k]) + 18 + 4;
    *x = bx;
    *y = g->tool_y + 4;
    *bw = gfx_text_w(fm_btn_label[i]) + 18;
}

static int fm_btn_enabled(const struct Win* w, int i) {
    if (i == 0) return w->dir != root_dir;
    if (i == 2 || i == 3) return vfs_can_write(w->dir);
    if (i == 7) return w->sel != (void*)0 && !w->sel->is_dir;
    if (i == 4 || i == 5) return w->sel != (void*)0 && vfs_can_delete(w->sel);
    return 1;
}

// the item under the pointer, or -1
static int fm_item_at(const struct Win* w, const struct fm_geo* g, int px, int py) {
    if (!in_rect(px, py, g->view_x, g->view_y, g->view_w, g->view_h)) return -1;
    int col = (px - g->view_x) / g->cell_w;
    int row = (py - g->view_y + w->scroll) / g->row_h;
    if (col >= g->cols) return -1;
    int idx = row * g->cols + col;
    return (idx >= 0 && idx < fm_items_n) ? idx : -1;
}

static void fm_ensure_visible(struct Win* w, const struct fm_geo* g, int idx) {
    int top = (idx / g->cols) * g->row_h;
    if (top < w->scroll) w->scroll = top;
    else if (top + g->row_h > w->scroll + g->view_h) w->scroll = top + g->row_h - g->view_h;
    if (w->scroll > g->max_scroll) w->scroll = g->max_scroll;
    if (w->scroll < 0) w->scroll = 0;
}

static void fm_reveal(struct Win* w) {
    fm_validate(w);
    fm_collect(w->dir);
    struct fm_geo g;
    fm_layout(w, &g);
    int idx = fm_sel_index(w);
    if (idx >= 0) fm_ensure_visible(w, &g, idx);
}

// scrollbar thumb: top and height, in screen coordinates
static void fm_thumb(const struct fm_geo* g, int scroll, int* ty, int* th) {
    if (g->max_scroll <= 0) { *ty = g->view_y; *th = g->view_h; return; }
    int h = g->view_h * g->view_h / g->content_h;
    if (h < 24) h = 24;
    if (h > g->view_h) h = g->view_h;
    *th = h;
    *ty = g->view_y + scroll * (g->view_h - h) / g->max_scroll;
}

// true if n is `anc` or lives somewhere below it
static int fm_inside(const struct FSNode* n, const struct FSNode* anc) {
    for (int i = 0; i < 64 && n != (void*)0; i++) {
        if (n == anc) return 1;
        if (n == root_dir) return 0;
        n = n->parent;
    }
    return 0;
}

// deletes n (and everything below it) after moving every window and the shell
// out of the doomed subtree, so nothing is left pointing into freed nodes
static int fm_delete(struct FSNode* n) {
    if (!vfs_can_delete(n)) return 0;
    if (fm_inside(current_dir, n)) current_dir = n->parent;
    for (int i = 0; i < win_max; i++) {
        struct Win* w = &wins[i];
        if (!w->used) continue;
        if (w->type == win_files) {
            if (w->dir != (void*)0 && w->dir->gen == w->dir_gen && fm_inside(w->dir, n)) {
                w->dir = n->parent; w->dir_gen = n->parent->gen; w->scroll = 0; w->prompt = pm_none;
            }
            if (w->sel != (void*)0 && w->sel->gen == w->sel_gen && fm_inside(w->sel, n)) w->sel = (void*)0;
        } else if (w->type == win_note && w->fnode != (void*)0 && w->fnode->gen == w->fnode_gen &&
                   fm_inside(w->fnode, n)) {
            // the notepad keeps its text but loses its file; ctrl+s will say so
        }
    }
    vfs_delete(n);
    return 1;
}

static int fm_name_ok(const char* s) {
    int n = 0;
    for (; s[n]; n++) {
        unsigned char c = (unsigned char)s[n];
        if (c <= 32 || c >= 127 || c == '/' || c == '|' || c == '>' || c == '<') return 0;
    }
    return n >= 1 && n <= 31;
}

static void fm_open_item(struct Win* w, struct FSNode* n) {
    int l = (int)strlen(n->name);
    if (n->is_dir) fm_goto(w, n);
    else if (n->size > strlen(n->data)) hex_open(n);  // a 0 byte inside: not text, and notepad would cut it there
    else if (l > 2 && (!strcmp(n->name + l - 2, ".c") || !strcmp(n->name + l - 2, ".h"))) ide_open(n);
    else wm_open_file(n);
}

// enter pressed in the name prompt (or confirm for delete)
static void fm_commit(struct Win* w) {
    if (w->prompt == pm_delete) {
        if (w->sel != (void*)0) { if (fm_delete(w->sel)) { w->sel = (void*)0; fm_msg(w, "deleted"); } else fm_msg(w, "permission denied"); }
        w->prompt = pm_none;
        return;
    }
    if (!fm_name_ok(w->pbuf)) { fm_msg(w, "that name is not valid (no spaces or / | < >)"); return; }
    if (w->prompt == pm_rename) {
        for (struct FSNode* c = w->dir->first_child; c != (void*)0; c = c->next_sibling)
            if (c != w->sel && strcmp(c->name, w->pbuf) == 0) { fm_msg(w, "something with that name already exists"); return; }
        if (w->sel != (void*)0) {
            if (!vfs_can_delete(w->sel)) { fm_msg(w, "permission denied"); w->prompt = pm_none; return; }
            strcpy(w->sel->name, w->pbuf);
        }
        w->msg[0] = '\0';
    } else {
        struct FSNode* n = vfs_create(w->dir, w->pbuf, w->prompt == pm_newdir);
        if (n == (void*)0) { fm_msg(w, vfs_can_write(w->dir) ? "something with that name already exists" : "permission denied"); return; }
        fm_select(w, n);
        w->msg[0] = '\0';
    }
    w->prompt = pm_none;
    fm_reveal(w);
}

static void fm_do_button(struct Win* w, int b) {
    w->msg[0] = '\0';
    switch (b) {
        case 0: if (w->dir != root_dir) fm_goto(w, w->dir->parent); break;
        case 1: fm_goto(w, user_home(current_user)); break;
        case 2: w->prompt = pm_newdir; w->plen = 0; w->pbuf[0] = '\0'; break;
        case 3: w->prompt = pm_newfile; w->plen = 0; w->pbuf[0] = '\0'; break;
        case 4:
            if (w->sel != (void*)0) {
                w->prompt = pm_rename;
                strcpy(w->pbuf, w->sel->name);
                w->plen = (int)strlen(w->pbuf);
            }
            break;
        case 5: if (w->sel != (void*)0) w->prompt = pm_delete; break;
        case 6: w->fview = !w->fview; w->scroll = 0; break;
        case 7: if (w->sel != (void*)0) hex_open(w->sel); break;
        default: break;
    }
}

// ---------------------------------------------------------------- window management
static int wm_new(int type) {
    if (type == win_web || type == win_snake || type == win_mines || type == win_photos || type == win_calc || type == win_tasks || type == win_pkgs || type == win_ide)   // one of each: bring it here instead
        for (int i = 0; i < win_max; i++)
            if (wins[i].used && wins[i].type == type) { wins[i].desk = wm_cur; wins[i].minimized = 0; wm_raise(i); inv_all(); return i; }
    int slot = -1;
    for (int i = 0; i < win_max; i++) if (!wins[i].used) { slot = i; break; }
    if (slot < 0) return -1;
    struct Win* w = &wins[slot];
    int n = (int)wm_serial++;

    w->used = 1;
    w->type = type;
    w->desk = wm_cur;
    w->minimized = 0;
    w->maxed = 0;
    w->page = 0;
    w->cx = w->cy = w->len = w->tlen = 0;
    w->line[0] = '\0';
    if (!w->tcap) w->text = note_none;               // a real buffer comes with the first character
    w->text[0] = '\0';
    w->fnode = (void*)0;
    w->dir = current_dir;                     // file manager starts where the shell is
    w->dir_gen = w->dir->gen;
    w->sel = (void*)0;
    w->scroll = 0;
    w->fview = 0;
    w->prompt = 0;
    w->msg[0] = '\0';
    int big = (gfx_w >= 1600);                // roomier windows on a big screen
    if (type == win_term) {
        int cols = big ? 110 : 80, rows = big ? 32 : 24;
        w->w = cols * 8 + 2 * win_border; w->h = rows * 16 + 2 * win_border + title_h; strcpy(w->title, "terminal");
    }
    else if (type == win_info)  { w->w = big ? 700 : 560; w->h = big ? 460 : 372; strcpy(w->title, "kittix control center"); }
    else if (type == win_files) { w->w = big ? 820 : 660; w->h = big ? 540 : 440; strcpy(w->title, "file manager"); }
    else if (type == win_web)   { w->w = big ? 960 : 720; w->h = big ? 680 : 540; strcpy(w->title, "web browser"); }
    else if (type == win_snake) { w->w = 16 * sn_w + 2 * win_border + 16; w->h = 16 * sn_h + 22 + 2 * win_border + title_h + 16; strcpy(w->title, "snake"); }
    else if (type == win_photos) { w->w = big ? 1000 : 760; w->h = big ? 700 : 520; strcpy(w->title, "photos"); }
    else if (type == win_calc)   { w->w = 300; w->h = 430; strcpy(w->title, "calculator"); }
    else if (type == win_tasks)  { w->w = big ? 640 : 580; w->h = big ? 520 : 440; strcpy(w->title, "task manager"); }
    else if (type == win_pkgs)   { w->w = big ? 680 : 600; w->h = big ? 520 : 440; strcpy(w->title, "packages"); pkgs_load(); }
    else if (type == win_hex)    { w->w = 650; w->h = big ? 620 : 480; strcpy(w->title, "hex viewer"); }
    else if (type == win_ide)    { w->w = big ? 1000 : 760; w->h = big ? 760 : 600; strcpy(w->title, "ide"); }
    else if (type == win_mines) { w->w = mn_cell * mn_n + 2 * win_border + 24; w->h = mn_cell * mn_n + 22 + 2 * win_border + title_h + 24; strcpy(w->title, "mines"); }
    else                        { w->w = big ? 620 : 480; w->h = big ? 420 : 332; strcpy(w->title, "notepad"); }
    w->x = 150 + (n * 32) % 160;      // cascade, clear of the desktop icons
    w->y = desk_y + 16 + (n * 28) % 112;
    wm_clamp(w);
    win_clear(w, type == win_note ? attr(c_black, c_white) : attr(c_gray, c_black));

    wm_order[wm_count++] = slot;

    if (type == win_term) {
        g_hook_win = w;
        print_hook = wm_hook;
        print("kittix window manager. type 'exit' to close this window,\n");
        print("'clear' to wipe it, F10 to leave the window manager.\n\n");
        print_hook = (void*)0;
        term_prompt(w);
    } else if (type == win_web) {
        web_init(w);
    } else if (type == win_snake) {
        sn_reset();
    } else if (type == win_mines) {
        mn_reset();
    } else if (type == win_photos) {
        photos_open();
    } else if (type == win_ide) {
        ide_init();
    } else if (type == win_note) {
        struct FSNode* f = find_node("~/note.txt");
        if (f != (void*)0 && !f->is_dir) {
            note_load(w, f);
        }
    }
    fx_open = slot;
    inv_all();
    return slot;
}

// opens a notepad on an existing file (double-click in the file manager)
static int wm_open_file(struct FSNode* node) {
    int slot = wm_new(win_note);
    if (slot < 0) return -1;
    struct Win* w = &wins[slot];
    note_load(w, node);
    w->fnode = node;
    w->fnode_gen = node->gen;
    note_retitle(w, "");
    return slot;
}

static void wm_close(int slot) {
    if (fx_open == slot) fx_open = -1;
    fx_zoom(slot, 0);                                 // while the window (and its program) still exists
    int t = task_of(slot);                            // closing a program's terminal or window ends it
    if (t >= 0 && t_app[t] == slot) { t_app[t] = -1; prog_kill(t); }   // its terminal gets the prompt back
    else if (t >= 0) { char buf[160]; prog_kill(t); prog_result(t, buf); t_term[t] = -1; if (t_app[t] >= 0) { int s = t_app[t]; t_app[t] = -1; wm_close(s); } }
    int idx = -1;
    for (int i = 0; i < wm_count; i++) if (wm_order[i] == slot) idx = i;
    if (idx < 0) return;
    for (int i = idx; i < wm_count - 1; i++) wm_order[i] = wm_order[i + 1];
    wm_count--;
    wins[slot].used = 0;
    inv_all();
}

// brings the bottom-most visible window of this desktop to the front
static void wm_cycle(void) {
    int first = -1, n = 0;
    for (int i = 0; i < wm_count; i++) {
        struct Win* w = &wins[wm_order[i]];
        if (w->desk != wm_cur || w->minimized) continue;
        if (first < 0) first = i;
        n++;
    }
    if (n < 2) return;
    wm_raise(wm_order[first]);
    inv_all();
}

static void wm_toggle_max(struct Win* w) {
    inv_win(w);
    if (!w->maxed) {
        w->sx = w->x; w->sy = w->y; w->sw = w->w; w->sh = w->h;
        w->x = 0; w->y = desk_y; w->w = gfx_w; w->h = desk_h;
        w->maxed = 1;
    } else {
        w->x = w->sx; w->y = w->sy; w->w = w->sw; w->h = w->sh;
        w->maxed = 0;
    }
    inv_win(w);
}

// arranges every visible window of this desktop in a grid: 1 = full desktop,
// 2-4 = two columns, 5+ = three columns. a short last row stretches to fill.
static void wm_tile(void) {
    int idx[win_max], n = 0;
    for (int i = 0; i < wm_count; i++) {
        struct Win* w = &wins[wm_order[i]];
        if (w->desk == wm_cur && !w->minimized) idx[n++] = wm_order[i];
    }
    if (n == 0) return;
    int cols = (n == 1) ? 1 : (n <= 4 ? 2 : 3);
    int rows = (n + cols - 1) / cols;
    int k = 0;
    for (int r = 0; r < rows; r++) {
        int in_row = (r == rows - 1) ? n - cols * (rows - 1) : cols;
        int row_h = desk_h / rows;
        int y0 = desk_y + r * row_h;
        int hh = (r == rows - 1) ? (desk_y + desk_h) - y0 : row_h;
        for (int c = 0; c < in_row; c++) {
            struct Win* w = &wins[idx[k++]];
            int col_w = gfx_w / in_row;
            int x0 = c * col_w;
            w->x = x0;
            w->y = y0;
            w->w = (c == in_row - 1) ? gfx_w - x0 : col_w;
            w->h = hh;
            w->maxed = 0;
        }
    }
    inv_all();
}

// ---------------------------------------------------------------- icons
// icons: smooth vector shapes (gfx_rrect16 / ring16 / line16), designed on a 96x96 grid and drawn at
// any size: 48 px on the desktop, 32 in the dock, 16 in title bars and menus. type 0 = "show desktop".
static void icon_draw(int type, int x, int y, int size) {
    int ox = x * 16, oy = y * 16, sz = size;
#define U(v) ((v) * sz / 6)                           /* grid units (96 across) -> 1/16 pixel */
#define X(v) (ox + U(v))
#define Y(v) (oy + U(v))
#define R(x_, y_, w_, h_, r_, t_, b_) gfx_rrect16(X(x_), Y(y_), U(w_), U(h_), U(r_), t_, b_, 256, 16)
#define L(x0_, y0_, x1_, y1_, w_, c_) gfx_line16(X(x0_), Y(y0_), X(x1_), Y(y1_), U(w_), c_, 256)
#define D(cx_, cy_, r_, t_, b_) R((cx_) - (r_), (cy_) - (r_), 2 * (r_), 2 * (r_), r_, t_, b_)
    int big = size >= 24;
    if (big) gfx_rrect16(X(10), Y(14), U(76), U(76), U(16), 0x000000, 0x000000, 70, U(10));   // soft shadow
    if (type == win_term) {
        R(6, 10, 84, 76, 14, 0x4A4F54, 0x1E2124);
        R(6, 10, 84, 18, 14, 0x6A7075, 0x50555A);
        gfx_rrect16(X(6), Y(22), U(84), U(6), 0, 0x3A3F44, 0x3A3F44, 256, 16);
        L(22, 40, 36, 52, 7, 0x8AE234);
        L(36, 52, 22, 64, 7, 0x8AE234);
        L(44, 66, 62, 66, 7, 0xD3D7CF);
    } else if (type == win_files) {                   // a blue folder with a sheet of paper
        R(8, 16, 36, 20, 6, 0x1A5FB4, 0x1A5FB4);
        R(8, 22, 80, 62, 8, 0x1A5FB4, 0x1C71D8);
        R(18, 28, 60, 36, 4, 0xFFFFFF, 0xDEDDDA);
        R(8, 36, 80, 48, 8, 0x62A0EA, 0x3584E4);
        L(12, 39, 84, 39, 2, 0x99C1F1);
    } else if (type == win_info) {                    // settings: sliders on a grey tile
        R(6, 6, 84, 84, 22, 0x8B8A8F, 0x5E5C64);
        for (int i = 0; i < 3; i++) L(24, 30 + 18 * i, 72, 30 + 18 * i, 6, 0xDEDDDA);
        static const int knob[3] = { 38, 60, 46 };
        for (int i = 0; i < 3; i++) { D(knob[i], 30 + 18 * i, 10, 0xFFFFFF, 0xFFFFFF); D(knob[i], 30 + 18 * i, 7, 0x62A0EA, 0x1C71D8); }
    } else if (type == win_note) {                    // a note with a pencil
        R(16, 6, 64, 84, 8, 0xFFFFFF, 0xEDEDED);
        R(16, 6, 64, 20, 8, 0xF8E45C, 0xF5C211);
        gfx_rrect16(X(16), Y(18), U(64), U(8), 0, 0xF5C211, 0xF5C211, 256, 16);
        for (int i = 0; i < 4; i++) L(28, 40 + 12 * i, i == 3 ? 48 : 68, 40 + 12 * i, 4, 0xB0AFAC);
        L(58, 82, 84, 56, 10, 0xE66100);
        L(82, 58, 87, 53, 10, 0xF6D32D);
        L(56, 84, 60, 80, 6, 0x3D3846);
    } else if (type == win_web) {                     // a globe
        D(48, 48, 40, 0x62A0EA, 0x1A5FB4);
        D(32, 34, 13, 0x8FF0A4, 0x2EC27E); D(42, 44, 10, 0x8FF0A4, 0x2EC27E);
        D(62, 62, 13, 0x57E389, 0x26A269); D(54, 72, 8, 0x57E389, 0x26A269); D(70, 30, 6, 0x8FF0A4, 0x2EC27E);
        gfx_ring16(X(48), Y(48), U(40), U(2), 0xFFFFFF, 90);
        gfx_ring16(X(48), Y(48), U(22), U(2), 0xFFFFFF, 60);
        L(8, 48, 88, 48, 2, 0xFFFFFF);
        gfx_rrect16(X(18), Y(12), U(32), U(24), U(16), 0xFFFFFF, 0xFFFFFF, 50, 16);   // a faint shine
    } else if (type == win_snake) {
        R(6, 6, 84, 84, 22, 0x57E389, 0x26A269);
        L(24, 70, 24, 46, 12, 0xF6F5F4); L(24, 46, 48, 46, 12, 0xF6F5F4);
        L(48, 46, 48, 26, 12, 0xF6F5F4); L(48, 26, 70, 26, 12, 0xF6F5F4);
        D(72, 26, 3, 0x241F31, 0x241F31);
        D(68, 68, 10, 0xF66151, 0xC01C28);
        L(68, 58, 72, 52, 3, 0x26A269);
    } else if (type == win_mines) {                   // a bomb with a lit fuse
        L(18, 54, 78, 54, 8, 0x3D3846); L(48, 24, 48, 84, 8, 0x3D3846);
        L(26, 32, 70, 76, 8, 0x3D3846); L(70, 32, 26, 76, 8, 0x3D3846);
        D(48, 54, 26, 0x77767B, 0x241F31);
        D(39, 45, 8, 0xFFFFFF, 0xC0BFBC);
        L(62, 32, 72, 18, 5, 0x986A44);
        D(74, 16, 7, 0xF8E45C, 0xFF7800);
    } else if (type == win_calc) {                    // a calculator: screen and keys
        R(14, 6, 68, 84, 12, 0x5E5C64, 0x3D3846);
        R(22, 14, 52, 20, 4, 0xC8E6C9, 0x9CCC9F);
        for (int r_ = 0; r_ < 3; r_++) for (int c_ = 0; c_ < 3; c_++)
            R(22 + c_ * 18, 42 + r_ * 15, 14, 10, 3, c_ == 2 ? 0xFFA348 : 0xDEDDDA, c_ == 2 ? 0xE66100 : 0xC0BFBC);
    } else if (type == win_tasks) {                   // task manager: a pulse line on a dark screen
        R(6, 10, 84, 72, 12, 0x3D3846, 0x241F31);
        L(16, 56, 32, 56, 5, 0x57E389); L(32, 56, 40, 30, 5, 0x57E389); L(40, 30, 50, 70, 5, 0x57E389);
        L(50, 70, 58, 46, 5, 0x57E389); L(58, 46, 80, 46, 5, 0x57E389);
    } else if (type == win_pkgs) {                    // packages: a cardboard box
        R(12, 34, 72, 52, 6, 0xCDAB8F, 0x986A44);
        R(6, 20, 84, 20, 4, 0xE5C9A8, 0x986A44);
        L(48, 22, 48, 52, 8, 0xF6F5F4);
    } else if (type == win_hex) {                     // hex viewer: rows of bytes on a dark page
        R(10, 6, 76, 84, 10, 0x5E5C64, 0x3D3846);
        for (int r_ = 0; r_ < 4; r_++) for (int c_ = 0; c_ < 3; c_++)
            R(20 + c_ * 20, 18 + r_ * 17, 15, 9, 3, (r_ + c_) % 3 ? 0x99C1F1 : 0xFFA348, (r_ + c_) % 3 ? 0x62A0EA : 0xE66100);
    } else if (type == win_ide) {                     // ide: </> on blue
        R(6, 10, 84, 76, 14, 0x3584E4, 0x1A5FB4);
        L(32, 34, 18, 48, 7, 0xFFFFFF); L(18, 48, 32, 62, 7, 0xFFFFFF);
        L(64, 34, 78, 48, 7, 0xFFFFFF); L(78, 48, 64, 62, 7, 0xFFFFFF);
        L(54, 28, 42, 68, 6, 0xF8E45C);
    } else if (type == win_photos) {                  // a photo card: sky, sun, hills
        R(6, 12, 84, 72, 10, 0xFFFFFF, 0xDEDDDA);
        gfx_clip_push(X(13) >> 4, Y(19) >> 4, (U(70) >> 4) + 1, (U(50) >> 4) + 1);
        R(13, 19, 70, 50, 0, 0x99C1F1, 0x62A0EA);
        D(64, 34, 8, 0xF8E45C, 0xF5C211);
        D(32, 86, 30, 0x8FF0A4, 0x2EC27E);
        D(66, 96, 36, 0x57E389, 0x26A269);
        gfx_clip_pop();
    } else {                                          // show desktop: a monitor
        R(6, 14, 84, 60, 8, 0x99C1F1, 0x3584E4);
        L(48, 74, 48, 84, 8, 0x77767B);
        L(30, 86, 66, 86, 7, 0x5E5C64);
    }
#undef U
#undef X
#undef Y
#undef R
#undef L
#undef D
}
static void draw_icon(int type, int x, int y, int u) { icon_draw(type, x, y, 16 * u); }
static void draw_mini_icon(int type, int x, int y) { icon_draw(type, x, y, 16); }

// ---------------------------------------------------------------- drawing: desktop
static const char* const launcher_name[desk_icons] = { "terminal", "file manager", "control center", "notepad", "web browser", "snake", "mines", "photos" };
static const int launcher_type[desk_icons] = { win_term, win_files, win_info, win_note, win_web, win_snake, win_mines, win_photos };

// desktop icon i: top to bottom, then a new column when the screen runs out
static void icon_pos(int i, int* x, int* y) {
    int pitch = (desk_h - 20) / desk_icons;          // squeeze a little before starting a second column
    pitch = pitch > icon_pitch ? icon_pitch : pitch < 80 ? 80 : pitch;
    int rows = (desk_h - 20) / pitch;
    if (rows < 1) rows = 1;
    *x = icon_x + (i / rows) * 110; *y = icon_y0 + (i % rows) * pitch;
}

// ---- the wallpaper: a teal glow, big rounded diamonds and the cat. it's made once per screen size
// (the whole screen, panels included) in fx_mem's third screen, then copied wherever the desktop shows.
static int wall_w, wall_h;                            // the size it was made for
static uint32_t* wall_buf(void) { return fx_mem ? (uint32_t*)fx_mem + 2 * gfx_max_w * gfx_max_h : 0; }

#define isqrt gfx_isqrt

// the outline of a square turned 45 degrees with round corners: centre, half-diagonal, colour
static void wall_diamond(uint32_t* o, int W, int H, int cx, int cy, int hd, uint32_t c, int alpha) {
    int a = hd * 181 >> 8, r = a * 3 / 10, sw = (H / 200 + 2) * 16;   // half side, corner radius, half stroke (1/16 px)
    int x0 = cx - hd - 8, x1 = cx + hd + 8, y0 = cy - hd - 8, y1 = cy + hd + 8;
    if (x0 < 0) x0 = 0;
    if (y0 < 0) y0 = 0;
    if (x1 > W) x1 = W;
    if (y1 > H) y1 = H;
    for (int y = y0; y < y1; y++)
        for (int x = x0; x < x1; x++) {
            int dx = (x - cx) * 16, dy = (y - cy) * 16;
            int u = (dx + dy) * 181 >> 8, v = (dy - dx) * 181 >> 8;   // turned 45 degrees
            int ax = (u < 0 ? -u : u) - (a - r) * 16, ay = (v < 0 ? -v : v) - (a - r) * 16, d;
            if (ax > 0 && ay > 0) d = isqrt(ax * ax + ay * ay) - r * 16;    // a round corner
            else d = (ax > ay ? ax : ay) - r * 16;
            int e = (d < 0 ? -d : d) - sw;
            if (e >= 16) continue;
            int cov = e <= 0 ? 256 : (16 - e) * 16;  // soft edge
            o[y * W + x] = gfx_mix(o[y * W + x], c, cov * alpha >> 8);
        }
}

static void wall_make(void) {
    if (wall_photo[0] && wall_photo_make()) { wall_w = gfx_w; wall_h = gfx_h; return; }
    int W = gfx_w, H = gfx_h, cx = W * 69 / 100, cy = H * 48 / 100;
    uint32_t* o = gfx_back();
    int r2 = (W * 4 / 5) * (W * 4 / 5) >> 10;
    for (int y = 0; y < H; y++)                       // the glow, brightest behind the cat
        for (int x = 0; x < W; x++) {
            int dx = x - cx, dy = y - cy, t = (dx * dx + dy * dy) / r2;
            if (t > 1023) t = 1023;
            o[y * W + x] = gfx_mix(0x087094, 0x032433, isqrt(t * 64));
        }
    wall_diamond(o, W, H, W * 615 / 1000, cy, H * 445 / 1000, 0x5E8C6E, 150);
    wall_diamond(o, W, H, W * 775 / 1000, cy, H * 445 / 1000, 0x5A63A8, 150);
    wall_diamond(o, W, H, W * 255 / 1000, -H * 4 / 100, H * 24 / 100, 0x5A63A8, 130);
    wall_diamond(o, W, H, W * 255 / 1000, H * 99 / 100, H * 24 / 100, 0x4E8A5A, 130);
    wall_diamond(o, W, H, -W * 9 / 100, cy, H * 42 / 100, 0x4A7890, 120);
    int cw = W * 12 / 100, ch = cw * cat_h / cat_w, kx = cx - cw / 2, ky = cy - ch / 2;
    int sx = cw / 2, sy = H / 90 + 2;                 // a soft shadow under the cat
    for (int y = -sy; y <= sy; y++)
        for (int x = -sx; x <= sx; x++) {
            int q = 256 - (x * x * 256 / (sx * sx) + y * y * 256 / (sy * sy));
            int px = cx + x, py = ky + ch + sy + y;
            if (q > 0 && px >= 0 && px < W && py >= 0 && py < H) o[py * W + px] = gfx_mix(o[py * W + px], 0x011218, q / 3);
        }
    gfx_clip_reset();
    gfx_mask(kx, ky, cw, ch, cat_mask, cat_w, cat_h, 0xF2F7FA, 256);
    uint32_t* wb = wall_buf();
    for (int i = 0; i < W * H; i++) wb[i] = o[i];
    wall_w = W; wall_h = H;
}

static void draw_desktop(void) {
    uint32_t* wb = wall_buf();
    if (wb) gfx_blit(0, 0, gfx_w, gfx_h, wb, gfx_w);
    else gfx_vgradient(0, 0, gfx_w, gfx_h, col_desk_top, col_desk_bot);
    for (int i = 0; i < desk_icons; i++) {
        int x, y;
        icon_pos(i, &x, &y);
        draw_icon(launcher_type[i], x, y, 3);
        int tw = gfx_text_w(launcher_name[i]);
        int tx = x + 24 - tw / 2, ty = y + 54;
        if (i == sel_icon) gfx_blend(tx - 4, ty - 2, tw + 8, 20, col_accent, 190);
        else gfx_text(tx + 1, ty + 1, launcher_name[i], 0x02141C, gfx_none);   // shadow
        gfx_text(tx, ty, launcher_name[i], col_white, gfx_none);
    }
}

// ---------------------------------------------------------------- drawing: windows
// title bar buttons: which = 0 close, 1 maximize, 2 minimize
static void btn_pos(const struct Win* w, int which, int* x, int* y) {
    *x = w->x + w->w - win_border - 2 - (which + 1) * (btn_w + 4);
    *y = w->y + win_border + (title_h - btn_h) / 2;
}

static void draw_button(int x, int y, int which, int maxed, uint32_t c) {   // flat glyphs, like xfce's dark theme
    int cx = x + btn_w / 2, cy = y + btn_h / 2;
    if (which == 0) {            // close: a thin x
        for (int k = 0; k < 2; k++) { gfx_line(cx - 4 + k, cy - 4, cx + 4 + k - 1, cy + 4, c); gfx_line(cx + 4 - k, cy - 4, cx - 4 - k + 1, cy + 4, c); }
    } else if (which == 1) {     // maximize: a square (two when maximized)
        if (maxed) { gfx_frame(cx - 2, cy - 5, 8, 7, c); gfx_fill(cx - 5, cy - 2, 8, 7, 0x333333); gfx_frame(cx - 5, cy - 2, 8, 7, c); }
        else gfx_frame(cx - 5, cy - 5, 10, 10, c);
    } else gfx_fill(cx - 5, cy + 3, 10, 2, c);   // minimize: a low bar
}

static void draw_cells(struct Win* w, int focused) {
    int cols = win_cols(w), rows = win_rows(w);
    int ox = cl_x(w), oy = cl_y(w);
    int note = (w->type == win_note);
    gfx_fill(ox, oy, cl_w(w), cl_h(w), note ? col_white : col_black);
    if (note) note_render(w);
    for (int r = 0; r < rows; r++) {
        for (int c = 0; c < cols; c++) {
            uint16_t v = w->cells[r * gw + c];
            uint8_t a = (uint8_t)(v >> 8);
            char ch = (char)(v & 0xFF);
            int bg = a >> 4;
            if (ch == ' ' && bg == (note ? c_white : c_black)) continue;
            gfx_glyph(ox + c * 8, oy + r * 16, ch, cell_pal[a & 15], cell_pal[bg]);
        }
    }
    if (focused && ((pit_ticks / 50) & 1) == 0) {      // blinking cursor
        int cx = w->cx >= cols ? cols - 1 : w->cx;
        int cy = w->cy >= rows ? rows - 1 : w->cy;
        if (note) {
            gfx_fill(ox + cx * 8, oy + cy * 16, 2, 16, col_black);
        } else {
            char ch = (char)(w->cells[cy * gw + cx] & 0xFF);
            gfx_fill(ox + cx * 8, oy + cy * 16, 8, 16, col_face);
            gfx_glyph(ox + cx * 8, oy + cy * 16, ch, col_black, col_face);
        }
    }
    if (note) {                                         // status bar with a save button
        int by = oy + cl_h(w) - note_bar_h;
        gfx_fill(ox, by, cl_w(w), note_bar_h, col_face);
        gfx_hline(ox, by, cl_w(w), col_lo);
        if (w->fnode != (void*)0) {
            char hb[64];
            int hn = 0;
            hb[0] = '\0';
            sb_str(hb, &hn, "ctrl+s saves "); sb_str(hb, &hn, note_has_file(w) ? w->fnode->name : "(deleted)");
            gfx_text(ox + 8, by + 4, hb, col_text_dim, gfx_none);
        } else {
            gfx_text(ox + 8, by + 4, "ctrl+s saves note.txt", col_text_dim, gfx_none);
        }
        int sx, sy;
        note_button_rect(w, &sx, &sy);
        gfx_fill(sx, sy, 64, 18, col_face);
        gfx_bevel(sx, sy, 64, 18, col_hi, col_dk);
        gfx_text(sx + 16, sy + 1, "save", col_black, gfx_none);
    }
}

// ---------------------------------------------------------------- file manager: drawing
static void fm_label(char* out, const char* name, int max) {     // shortens a name to max chars with a ~
    int n = (int)strlen(name);
    if (n <= max) { strcpy(out, name); return; }
    for (int i = 0; i < max - 1; i++) out[i] = name[i];
    out[max - 1] = '~';
    out[max] = '\0';
}

static void draw_files(struct Win* w) {
    fm_validate(w);
    fm_collect(w->dir);
    struct fm_geo g;
    fm_layout(w, &g);

    char path[96], b[96];
    int n;
    fm_path(w->dir, path, (int)sizeof path);
    n = 0; b[0] = '\0';
    sb_str(b, &n, "files: "); sb_str(b, &n, path);
    b[31] = '\0';
    strcpy(w->title, b);

    gfx_fill(g.ox, g.oy, g.cw, g.ch, col_face);

    // toolbar
    for (int i = 0; i < fm_btns; i++) {
        int bx, by, bw;
        fm_btn_rect(&g, i, &bx, &by, &bw);
        int on = fm_btn_enabled(w, i);
        gfx_fill(bx, by, bw, 24, col_face);
        gfx_bevel(bx, by, bw, 24, col_hi, col_dk);
        gfx_bevel(bx + 1, by + 1, bw - 2, 22, col_hi2, col_lo);
        gfx_text(bx + 9, by + 4, fm_btn_label[i], on ? col_black : 0x9A9EA2, gfx_none);
    }
    gfx_hline(g.ox, g.loc_y - 1, g.cw, col_lo);
    gfx_hline(g.ox, g.loc_y, g.cw, col_hi);

    // location bar
    gfx_text(g.ox + 8, g.loc_y + 6, "location:", col_text_dim, gfx_none);
    int lx = g.ox + 88, lw = g.cw - 96;
    if (lw > 8) {
        gfx_fill(lx, g.loc_y + 3, lw, 22, col_white);
        gfx_bevel(lx, g.loc_y + 3, lw, 22, col_lo, col_hi);
        gfx_clip_push(lx + 2, g.loc_y + 4, lw - 4, 20);
        gfx_text(lx + 6, g.loc_y + 6, path, col_black, gfx_none);
        gfx_clip_pop();
    }

    // folder tree
    if (g.tree_w) {
        int tx = g.ox, ty = g.body_y, tw = g.tree_w - 4, th = g.body_h;
        gfx_fill(tx, ty, tw, th, col_white);
        gfx_bevel(tx, ty, tw, th, col_lo, col_hi);
        gfx_clip_push(tx + 2, ty + 2, tw - 4, th - 4);
        fm_tree_n = 0;
        fm_tree_add(root_dir, 0);
        for (int i = 0; i < fm_tree_n; i++) {
            int ry = ty + 2 + i * fm_tree_row;
            int rx = tx + 6 + fm_tree_depth[i] * 14;
            int cur = (fm_tree[i] == w->dir);
            const char* nm = fm_tree[i] == root_dir ? "/" : fm_tree[i]->name;
            int tw2 = gfx_text_w(nm);
            if (cur) gfx_fill(rx + 18, ry, tw2 + 6, fm_tree_row, col_blue);
            draw_mini_icon(win_files, rx, ry + 1);
            gfx_text(rx + 21, ry + 1, nm, cur ? col_white : col_black, gfx_none);
        }
        gfx_clip_pop();
    }

    // item pane
    gfx_fill(g.main_x, g.body_y, g.main_w, g.body_h, col_white);
    gfx_bevel(g.main_x, g.body_y, g.main_w, g.body_h, col_lo, col_hi);
    if (w->fview) {
        int hx = g.view_x, hy = g.body_y + 2, hw = g.view_w + fm_sb_w;
        gfx_fill(hx, hy, hw, fm_head_h, col_face);
        gfx_bevel(hx, hy, hw, fm_head_h, col_hi, col_lo);
        gfx_text(hx + 28, hy + 2, "name", col_black, gfx_none);
        gfx_text(hx + g.view_w - 150, hy + 2, "size", col_black, gfx_none);
        gfx_text(hx + g.view_w - 72, hy + 2, "type", col_black, gfx_none);
    }

    gfx_clip_push(g.view_x, g.view_y, g.view_w, g.view_h);
    for (int i = 0; i < fm_items_n; i++) {
        struct FSNode* it = fm_items[i];
        int rx = g.view_x + (i % g.cols) * g.cell_w;
        int ry = g.view_y + (i / g.cols) * g.row_h - w->scroll;
        if (ry + g.row_h <= g.view_y || ry >= g.view_y + g.view_h) continue;
        int sel = (it == w->sel);
        char lab[40];
        if (!w->fview) {
            draw_icon(it->is_dir ? win_files : win_note, rx + (g.cell_w - 32) / 2, ry + 6, 2);
            fm_label(lab, it->name, 11);
            int tw = gfx_text_w(lab), tx = rx + (g.cell_w - tw) / 2, ty = ry + 46;
            if (sel) {
                gfx_fill(tx - 3, ty - 1, tw + 6, 18, col_sel);
                gfx_frame(tx - 3, ty - 1, tw + 6, 18, col_white);
                gfx_text(tx, ty, lab, col_white, gfx_none);
            } else {
                gfx_text(tx, ty, lab, col_black, gfx_none);
            }
        } else {
            if (sel) gfx_fill(rx, ry, g.view_w, fm_row_h, col_blue);
            uint32_t tc = sel ? col_white : col_black;
            draw_mini_icon(it->is_dir ? win_files : win_note, rx + 6, ry + 2);
            fm_label(lab, it->name, (g.view_w - 28 - 160) / 8 > 4 ? (g.view_w - 28 - 160) / 8 : 4);
            gfx_text(rx + 28, ry + 2, lab, tc, gfx_none);
            if (!it->is_dir) {
                char sz[16];
                int sn = 0;
                sz[0] = '\0';
                sb_num(sz, &sn, (uint32_t)strlen(it->data));
                gfx_text(rx + g.view_w - 150, ry + 2, sz, tc, gfx_none);
            }
            gfx_text(rx + g.view_w - 72, ry + 2, it->is_dir ? "folder" : "file", sel ? col_white : col_text_dim, gfx_none);
        }
    }
    if (fm_items_n == 0) gfx_text(g.view_x + 12, g.view_y + 10, "(this folder is empty)", col_text_dim, gfx_none);
    gfx_clip_pop();

    // scrollbar
    int sx = g.view_x + g.view_w;
    gfx_fill(sx, g.view_y, fm_sb_w, g.view_h, 0xC0C4C8);
    if (g.max_scroll > 0) {
        int ty, th;
        fm_thumb(&g, w->scroll, &ty, &th);
        gfx_fill(sx, ty, fm_sb_w, th, col_face);
        gfx_bevel(sx, ty, fm_sb_w, th, col_hi, col_dk);
    }

    // name prompt / delete confirmation
    if (w->prompt) {
        int py = g.prompt_y;
        gfx_fill(g.ox, py, g.cw, fm_prompt_h, col_face);
        gfx_hline(g.ox, py, g.cw, col_lo);
        gfx_hline(g.ox, py + 1, g.cw, col_hi);
        if (w->prompt == pm_delete) {
            n = 0; b[0] = '\0';
            sb_str(b, &n, "delete '"); sb_str(b, &n, w->sel ? w->sel->name : "");
            sb_str(b, &n, w->sel && w->sel->is_dir ? "' and everything in it?" : "'?");
            gfx_text(g.ox + 10, py + 8, b, 0xA02020, gfx_none);
            gfx_text(g.ox + 10 + gfx_text_w(b) + 16, py + 8, "enter = yes, esc = no", col_text_dim, gfx_none);
        } else {
            const char* lab = w->prompt == pm_newdir ? "new folder:" : (w->prompt == pm_newfile ? "new file:" : "rename to:");
            int lw2 = gfx_text_w(lab);
            gfx_text(g.ox + 10, py + 8, lab, col_black, gfx_none);
            int fx = g.ox + 18 + lw2, fw = 11 * 8 + 12 + 20 * 8;
            if (fx + fw > g.ox + g.cw - 8) fw = g.ox + g.cw - 8 - fx;
            if (fw > 24) {
                gfx_fill(fx, py + 4, fw, 22, col_white);
                gfx_bevel(fx, py + 4, fw, 22, col_lo, col_hi);
                gfx_clip_push(fx + 2, py + 5, fw - 4, 20);
                int tw = gfx_text(fx + 6, py + 8, w->pbuf, col_black, gfx_none);
                if (((pit_ticks / 50) & 1) == 0) gfx_fill(fx + 6 + tw, py + 8, 2, 16, col_black);
                gfx_clip_pop();
                gfx_text(fx + fw + 10, py + 8, "enter = ok, esc = cancel", col_text_dim, gfx_none);
            }
        }
    }

    // status bar
    gfx_fill(g.ox, g.status_y, g.cw, fm_status_h, col_face);
    gfx_hline(g.ox, g.status_y, g.cw, col_lo);
    gfx_hline(g.ox, g.status_y + 1, g.cw, col_hi);
    if (w->msg[0]) {
        gfx_text(g.ox + 8, g.status_y + 4, w->msg, 0xA02020, gfx_none);
    } else {
        int dirs = 0;
        for (int i = 0; i < fm_items_n; i++) if (fm_items[i]->is_dir) dirs++;
        n = 0; b[0] = '\0';
        sb_num(b, &n, (uint32_t)fm_items_n); sb_str(b, &n, fm_items_n == 1 ? " item (" : " items (");
        sb_num(b, &n, (uint32_t)dirs); sb_str(b, &n, dirs == 1 ? " folder, " : " folders, ");
        sb_num(b, &n, (uint32_t)(fm_items_n - dirs)); sb_str(b, &n, fm_items_n - dirs == 1 ? " file)" : " files)");
        if (w->sel != (void*)0) {
            sb_str(b, &n, "   selected: "); sb_str(b, &n, w->sel->name);
            if (!w->sel->is_dir) {
                sb_str(b, &n, ", "); sb_num(b, &n, (uint32_t)strlen(w->sel->data)); sb_str(b, &n, " bytes");
            }
        }
        gfx_clip_push(g.ox, g.status_y, g.cw, fm_status_h);
        gfx_text(g.ox + 8, g.status_y + 4, b, col_black, gfx_none);
        gfx_clip_pop();
    }
}

// a filled rectangle with smooth round corners: plain fills, the anti-aliased shape only in the corners
static void round_fill(int x, int y, int w, int h, int r, uint32_t c) {
    gfx_fill(x + r, y, w - 2 * r, h, c);
    gfx_fill(x, y + r, r, h - 2 * r, c);
    gfx_fill(x + w - r, y + r, r, h - 2 * r, c);
    for (int i = 0; i < 4; i++) {
        gfx_clip_push(i & 1 ? x + w - r : x, i & 2 ? y + h - r : y, r, r);
        gfx_rrect16(x * 16, y * 16, w * 16, h * 16, r * 16, c, c, 256, 16);
        gfx_clip_pop();
    }
}

// a soft shadow, drawn only around the window (and under its cut-off corners), never under it
static void win_shadow_draw(int x, int y, int w, int h, int alpha) {
    int S = win_shadow, r = 8;
    const int bx[8][4] = { { x - S, y - S, w + 2 * S, S }, { x - S, y + h, w + 2 * S, S }, { x - S, y, S, h }, { x + w, y, S, h },
                           { x, y, r, r }, { x + w - r, y, r, r }, { x, y + h - r, r, r }, { x + w - r, y + h - r, r, r } };
    for (int i = 0; i < 8; i++) {
        gfx_clip_push(bx[i][0], bx[i][1], bx[i][2], bx[i][3]);
        gfx_rrect16(x * 16, (y + 4) * 16, w * 16, h * 16, 10 * 16, 0, 0, alpha, 32 * 16);
        gfx_clip_pop();
    }
}

// a dark window: soft shadow, round corners, flat title bar, title centred, icon left, buttons right
static void draw_win(struct Win* w, int focused) {
    int x = w->x, y = w->y, ww = w->w, hh = w->h;
    uint32_t fr = focused ? col_frame : col_frame_off;
    if (w->maxed) { gfx_fill(x, y, ww, hh, fr); gfx_frame(x, y, ww, hh, 0x141414); }
    else {
        win_shadow_draw(x, y, ww, hh, focused ? 150 : 90);
        round_fill(x, y, ww, hh, 8, 0x141414);
        round_fill(x + 1, y + 1, ww - 2, hh - 2, 7, fr);
        if (focused) gfx_hline(x + 7, y + 1, ww - 14, 0x444444);   // a faint top highlight
    }
    int tx = x + win_border, ty = y + win_border, tw = ww - 2 * win_border;
    draw_mini_icon(w->type, tx + 4, ty + (title_h - 16) / 2);
    int left = tx + 26, right = tx + tw - 3 * (btn_w + 4) - 8, textw = gfx_text_font_w(font_bold, w->title);
    int ttx = x + (ww - textw) / 2;
    if (ttx + textw > right) ttx = right - textw;
    if (ttx < left) ttx = left;
    gfx_clip_push(left, ty, right - left, title_h);
    gfx_text_font(font_bold, ttx, ty + (title_h - gfx_font_h(font_bold)) / 2, w->title, focused ? col_bar_text : 0x858585);
    gfx_clip_pop();
    for (int i = 0; i < 3; i++) {
        int bx, by;
        btn_pos(w, i, &bx, &by);
        draw_button(bx, by, i, w->maxed, focused ? 0xD8D8D8 : 0x7A7A7A);
    }

    gfx_clip_push(cl_x(w), cl_y(w), cl_w(w), cl_h(w));
    if (w->type == win_info) draw_info(w);
    else if (w->type == win_files) draw_files(w);
    else if (w->type == win_web) draw_web(w);
    else if (w->type == win_snake) draw_snake(w);
    else if (w->type == win_mines) draw_mines(w);
    else if (w->type == win_photos) draw_photos(w);
    else if (w->type == win_calc) draw_calc(w);
    else if (w->type == win_tasks) draw_tasks(w);
    else if (w->type == win_pkgs) draw_pkgs(w);
    else if (w->type == win_hex) draw_hex(w);
    else if (w->type == win_ide) draw_ide(w);
    else if (w->type == win_app) draw_app(w);
    else draw_cells(w, focused);
    gfx_clip_pop();
}

// ---------------------------------------------------------------- drawing: taskbar, panel, menu
static int tb_count(void) {
    int n = 0;
    for (int i = 0; i < win_max; i++) if (wins[i].used && wins[i].desk == wm_cur) n++;
    return n;
}

// the top panel's right side, right to left: user name, clock, desktop switcher. tasks fill the middle.
static void clock_text(char* out) { int n = 0; out[0] = '\0'; sb_str(out, &n, clock_bot); sb_str(out, &n, "  "); sb_str(out, &n, clock_top); }
static int pager_x0(void) {
    char ct[40];
    clock_text(ct);
    return gfx_w - 12 - gfx_text_w(users[current_user].name) - 20 - gfx_text_w(ct) - 18 - (win_desks * (pg_w + 3) - 3);
}
static void pager_pos(int d, int* x, int* y) { *x = pager_x0() + d * (pg_w + 3); *y = (taskbar_h - pg_h) / 2; }
static int tb_x0(void) { return apps_w + 6; }
static int tb_bw(int n) {
    int bw = (pager_x0() - 12 - tb_x0()) / (n ? n : 1);
    return bw > 220 ? 220 : bw;
}

static void draw_taskbar(int fi) {
    gfx_blend(0, 0, gfx_w, taskbar_h, col_bar, 215);  // see-through: the wallpaper glows through a little
    gfx_hline(0, taskbar_h - 1, gfx_w, col_bar_line);
    // applications: the cat and the word
    if (wm_menu) gfx_fill(0, 0, apps_w, taskbar_h - 1, col_bar_hi);
    gfx_mask(10, 7, 24, 16, cat_mask, cat_w, cat_h, col_white, 256);
    gfx_text(42, 7, "Applications", col_bar_text, gfx_none);
    // one button per window on this desktop
    int n = tb_count(), bw = tb_bw(n), bx = tb_x0();
    if (wm_mode) {
        gfx_fill(bx, 5, 380, taskbar_h - 10, 0xC03030);
        gfx_text(bx + 8, 7, wm_mode == 1 ? "move window: arrow keys, enter = done" : "resize window: arrow keys, enter = done", col_white, gfx_none);
    } else for (int i = 0; i < win_max; i++) {
        if (!wins[i].used || wins[i].desk != wm_cur) continue;
        if (i == fi) { gfx_fill(bx + 1, 3, bw - 4, taskbar_h - 7, col_bar_hi); gfx_hline(bx + 1, taskbar_h - 4, bw - 4, col_accent); }
        draw_mini_icon(wins[i].type, bx + 7, 7);
        gfx_clip_push(bx + 28, 0, bw - 34, taskbar_h);
        gfx_text(bx + 28, 7, wins[i].title, wins[i].minimized ? col_bar_dim : col_bar_text, gfx_none);
        gfx_clip_pop();
        bx += bw;
    }
    // desktop switcher: a box per desktop, with a little bar for each window on it
    for (int d = 0; d < win_desks; d++) {
        int px, py, k = 0;
        pager_pos(d, &px, &py);
        gfx_fill(px, py, pg_w, pg_h, d == wm_cur ? 0x5C5C5C : 0x1E1E1E);
        gfx_frame(px, py, pg_w, pg_h, d == wm_cur ? 0x8A8A8A : 0x3A3A3A);
        for (int i = 0; i < win_max && k < 3; i++)
            if (wins[i].used && wins[i].desk == d && !wins[i].minimized) { gfx_fill(px + 4 + k * 2, py + 4 + k * 3, 14, 6, 0xB8B8B8); k++; }
    }
    char ct[40];
    clock_text(ct);
    int ux = gfx_w - 12 - gfx_text_w(users[current_user].name);
    gfx_text(ux - 20 - gfx_text_w(ct), 7, ct, col_bar_text, gfx_none);
    gfx_text(ux, 7, users[current_user].name, col_bar_text, gfx_none);
}

struct kitem { const char* label; const char* key; };
static const struct kitem k_items[] = {
    { "terminal", "F2" }, { "file manager", "F12" }, { "control center", "F3" }, { "notepad", "F9" }, { "web browser", "" }, { "snake", "" }, { "mines", "" }, { "photos", "" },
    { "calculator", "" }, { "task manager", "" }, { "packages", "" }, { "hex viewer", "" }, { "ide", "" },
    { (const char*)0, "" },
    { "next window", "F1" }, { "tile windows", "F8" },
    { (const char*)0, "" },
    { "logout", "F10" },
};
#define k_items_n ((int)(sizeof(k_items) / sizeof(k_items[0])))
// installed apps: /usr/share/applications/*.desktop (Name= and Exec=), listed after "ide"
enum { k_apps_at = desk_icons + 5, ma_max = 16 };
static const int more_type[k_apps_at - desk_icons] = { win_calc, win_tasks, win_pkgs, win_hex, win_ide };   // k_items after the desktop's
static char ma_name[ma_max][32], ma_exec[ma_max][64];
static int ma_n;
static void menu_apps_load(void) {
    ma_n = 0;
    struct FSNode* d = vfs_lookup("/usr/share/applications");
    for (struct FSNode* c = d && d->is_dir ? d->first_child : 0; c && ma_n < ma_max; c = c->next_sibling) {
        int nl = (int)strlen(c->name);
        if (c->is_dir || nl < 9 || strcmp(c->name + nl - 8, ".desktop")) continue;
        ma_name[ma_n][0] = ma_exec[ma_n][0] = 0;
        for (const char* l = c->data; *l; ) {
            char* to = !strncmp(l, "Name=", 5) ? ma_name[ma_n] : !strncmp(l, "Exec=", 5) ? ma_exec[ma_n] : 0;
            int lim = to == ma_name[ma_n] ? 31 : 63, k = 0;
            if (to) { l += 5; while (l[k] && l[k] != '\n' && l[k] != '\r' && k < lim) { to[k] = l[k]; k++; } to[k] = 0; }
            while (*l && *l != '\n') l++;
            if (*l) l++;
        }
        if (ma_name[ma_n][0] && ma_exec[ma_n][0]) ma_n++;
    }
}
static int menu_n(void) { return k_items_n + ma_n; }
static const char* menu_label(int i) { return i < k_apps_at ? k_items[i].label : i < k_apps_at + ma_n ? ma_name[i - k_apps_at] : k_items[i - ma_n].label; }
static const char* menu_key(int i) { return i < k_apps_at ? k_items[i].key : i < k_apps_at + ma_n ? "" : k_items[i - ma_n].key; }
enum { menu_w = 240, menu_item_h = 26, menu_sep_h = 9, menu_pad = 5, menu_x = 2 };
#define menu_top (taskbar_h + 2)

static int menu_height(void) {
    int h = 2 * menu_pad;
    for (int i = 0; i < menu_n(); i++) h += menu_label(i) ? menu_item_h : menu_sep_h;
    return h;
}

static int menu_item_y(int idx) {            // y of item idx relative to the menu top
    int y = menu_pad;
    for (int i = 0; i < idx; i++) y += menu_label(i) ? menu_item_h : menu_sep_h;
    return y;
}

// -1 if (px, py) is not on a menu item
static int menu_item_at(int px, int py) {
    int top = menu_top;
    if (!in_rect(px, py, menu_x, top, menu_w, menu_height())) return -1;
    for (int i = 0; i < menu_n(); i++) {
        if (!menu_label(i)) continue;
        if (in_rect(px, py, menu_x + 3, top + menu_item_y(i), menu_w - 6, menu_item_h)) return i;
    }
    return -1;
}

static void draw_menu(void) {
    int h = menu_height(), top = menu_top;
    gfx_fill(menu_x, top, menu_w, h, col_bar);
    gfx_frame(menu_x, top, menu_w, h, col_bar_line);
    for (int i = 0; i < menu_n(); i++) {
        int iy = top + menu_item_y(i);
        if (!menu_label(i)) { gfx_hline(menu_x + 8, iy + 4, menu_w - 16, 0x444444); continue; }
        int on = (i == wm_menu_sel);
        if (on) gfx_fill(menu_x + 3, iy, menu_w - 6, menu_item_h, col_accent);
        if (i < k_apps_at + ma_n) draw_mini_icon(i < desk_icons ? launcher_type[i] : i < k_apps_at ? more_type[i - desk_icons] : win_term, menu_x + 10, iy + 5);
        gfx_text(menu_x + 34, iy + 5, menu_label(i), on ? col_white : col_bar_text, gfx_none);
        int kw = gfx_text_w(menu_key(i));
        gfx_text(menu_x + menu_w - 12 - kw, iy + 5, menu_key(i), on ? col_white : col_bar_dim, gfx_none);
    }
}

// ---- the dock: show desktop | terminal, files, web, control center | notepad
static const int dock_type[dock_items] = { 0, win_term, win_files, win_web, win_info, win_note };
static int dock_w(void) { return 12 + dock_items * dock_pitch + 2 * dock_sep; }
static int dock_item_x(int i) { return (gfx_w - dock_w()) / 2 + 6 + i * dock_pitch + (i >= 1 ? dock_sep : 0) + (i >= 5 ? dock_sep : 0); }
static int dock_at(int px, int py) {
    for (int i = 0; i < dock_items; i++) if (in_rect(px, py, dock_item_x(i), panel_y + 6, dock_pitch, dock_h)) return i;
    return -1;
}

static void draw_panel(void) {                        // the dock
    int x = (gfx_w - dock_w()) / 2, y = panel_y + 6;
    gfx_rrect16((x - 1) * 16, (y - 1) * 16, (dock_w() + 2) * 16, (dock_h + 2) * 16, 13 * 16, 0x000000, 0x000000, 110, 16);
    gfx_rrect16(x * 16, y * 16, dock_w() * 16, dock_h * 16, 12 * 16, 0x3A3A3A, col_bar, 200, 16);   // see-through glass
    gfx_vline(dock_item_x(1) - dock_sep / 2 - 1, y + 9, dock_h - 18, 0x555555);
    gfx_vline(dock_item_x(5) - dock_sep / 2 - 1, y + 9, dock_h - 18, 0x555555);
    for (int i = 0; i < dock_items; i++) {
        int ix = dock_item_x(i) + 6, iy = y + 6;
        draw_icon(dock_type[i], ix, iy, 2);
    }
}

static void compose(int x, int y, int w, int h) {    // paints that part of the screen into the back buffer
    if (wall_buf() && (wall_w != gfx_w || wall_h != gfx_h)) wall_make();
    gfx_clip_reset();
    gfx_clip_push(x, y, w, h);

    draw_desktop();
    int fi = wm_focus();
    for (int i = 0; i < wm_count; i++) {
        struct Win* win = &wins[wm_order[i]];
        if (win->desk == wm_cur && !win->minimized) draw_win(win, wm_order[i] == fi);
    }
    snap_preview();
    draw_taskbar(fi);
    draw_panel();
    if (wm_menu) draw_menu();
    extras_draw();
    gfx_clip_reset();
}

static void render(void) {
    if (!dirty) return;
    int x = dirty_x0, y = dirty_y0, w = dirty_x1 - dirty_x0, h = dirty_y1 - dirty_y0;
    dirty = 0;
    compose(x, y, w, h);
    gfx_present(x, y, w, h);
}

// ---------------------------------------------------------------- 3d effects
// switching desktops turns a cube with one desktop on each side; windows zoom and fade in and out.
// both are drawn in software from two snapshots of the screen (before and after) in fx_mem.
// no floats in the kernel: angles and fractions are fixed-point, 1024 = a quarter turn or 1.0.

static int fx_sin(int a) {                            // sin(a / 1024 * 90 degrees) * 4096, a in 0..1024
    int x = a * 6434 / 1024, x2 = x * x >> 12, t = x, r = x;   // x: the angle in radians * 4096
    for (int k = 2; k <= 6; k += 2) { t = -t * x2 / (k * (k + 1) * 4096); r += t; }   // taylor series
    return r;
}
static int fx_ease(int t) { return (t * t >> 10) * (3072 - 2 * t) >> 10; }   // smooth start and stop
static uint32_t fx_shade(uint32_t c, uint32_t b) {   // b: brightness, 256 = unchanged
    return ((c & 0xFF00FFu) * b >> 8 & 0xFF00FFu) | ((c & 0xFF00u) * b >> 8 & 0xFF00u);
}
static uint32_t fx_mix(uint32_t a, uint32_t b, uint32_t al) {   // al: 0 = a .. 256 = b
    return (((a & 0xFF00FFu) * (256 - al) + (b & 0xFF00FFu) * al) >> 8 & 0xFF00FFu) |
           (((a & 0xFF00u) * (256 - al) + (b & 0xFF00u) * al) >> 8 & 0xFF00u);
}
static void fx_snap(uint32_t* to, int n) { uint32_t* bb = gfx_back(); for (int i = 0; i < n; i++) to[i] = bb[i]; }

// one side of the cube: tex fills the strip between edge points (x0, z0) and (x1, z1), already turned.
// zc: the camera's distance from the cube's centre; screen x = cx + d * x / depth
static void fx_side(const uint32_t* tex, int x0, int z0, int x1, int z1, int zc, int bright) {
    uint32_t* o = gfx_back();
    int W = gfx_w, H = panel_y, d = W, hh = H / 2;
    int zz0 = zc - z0, zz1 = zc - z1;
    int sx0 = W / 2 + d * x0 / zz0, sx1 = W / 2 + d * x1 / zz1, n = sx1 - sx0;
    if (n <= 0) return;                               // turned away from us
    int iz0 = (1 << 24) / zz0, iz1 = (1 << 24) / zz1, uz1 = W * iz1;   // 1/depth and u/depth: linear on screen
    for (int sx = sx0 < 0 ? 0 : sx0; sx < sx1 && sx < W; sx++) {
        int k = sx - sx0;
        int iz = iz0 + (iz1 - iz0) * k / n;
        int u = (uz1 / n * k + uz1 % n * k / n) / iz;
        if (u < 0) u = 0;
        if (u >= W) u = W - 1;
        int half = hh * (d * iz >> 12) >> 12;        // nearer = taller
        if (half <= 0) continue;
        int y0 = hh - half, vstep = (H << 16) / (2 * half);
        int ys = y0 < 0 ? 0 : y0, ye = hh + half > H ? H : hh + half, v = (ys - y0) * vstep;
        const uint32_t* col = tex + u;
        uint32_t* out = o + ys * W + sx;
        for (int y = ys; y < ye; y++, v += vstep, out += W) {
            int vy = v >> 16;
            *out = fx_shade(col[(vy < H ? vy : H - 1) * W], (uint32_t)bright);
        }
    }
}

static void desk_switch(int d) {
    if (d == wm_cur) return;
    if (!fx_mem) { wm_cur = d; inv_all(); return; }
    uint32_t* A = (uint32_t*)fx_mem, *B = A + gfx_max_w * gfx_max_h;
    int W = gfx_w, H = panel_y, h = W / 2, dir = d > wm_cur ? 1 : -1;
    compose(0, 0, gfx_w, gfx_h); fx_snap(A, W * H);
    wm_cur = d;
    compose(0, 0, gfx_w, gfx_h); fx_snap(B, W * H);  // the panel below the cube is the new desktop's already
    uint32_t t0 = pit_ticks, dur = 40;               // 0.4 s
    for (;;) {
        uint32_t el = pit_ticks - t0;
        if (el > dur) el = dur;
        int t = (int)(el * 1024 / dur), e = fx_ease(t);
        int sn = fx_sin(e) * dir, cs = fx_sin(1024 - e);
        int zoom = (t <= 512 ? fx_sin(t * 2) : fx_sin(2048 - t * 2)) * (W / 2) >> 12;   // back off mid-turn
        int zc = h + W + zoom;
        uint32_t* o = gfx_back();
        for (int i = 0; i < W * H; i++) o[i] = 0x0C1018;
        // the old desktop is the front side (its normal points at us); the new one is the side we turn to
        int bx = dir * h;
        fx_side(A, (-h * cs - h * sn) >> 12, (-h * sn + h * cs) >> 12, (h * cs - h * sn) >> 12, (h * sn + h * cs) >> 12,
                zc, 80 + 176 * cs / 4096);
        int bz0 = dir > 0 ? h : -h, bz1 = -bz0;
        fx_side(B, (bx * cs - bz0 * sn) >> 12, (bx * sn + bz0 * cs) >> 12, (bx * cs - bz1 * sn) >> 12, (bx * sn + bz1 * cs) >> 12,
                zc, 80 + 176 * (sn * dir) / 4096);
        gfx_present(0, 0, W, H);
        if (el >= dur) break;
    }
    inv_all();
}

// a window grows from 60% and fades in (opening) or the reverse (closing)
static void fx_zoom(int slot, int opening) {
    struct Win* w = &wins[slot];
    if (!fx_mem || !w->used || w->minimized || w->desk != wm_cur) return;
    uint32_t* A = (uint32_t*)fx_mem, *B = A + gfx_max_w * gfx_max_h, *o = gfx_back();
    int W = gfx_w, n = W * gfx_h;
    compose(0, 0, gfx_w, gfx_h); fx_snap(B, n);
    w->minimized = 1;
    compose(0, 0, gfx_w, gfx_h); fx_snap(A, n);
    w->minimized = 0;
    int S = w->maxed ? 0 : win_shadow, x0 = w->x - S < 0 ? 0 : w->x - S, y0 = w->y - S < 0 ? 0 : w->y - S;
    int x1 = w->x + w->w + S > W ? W : w->x + w->w + S, y1 = w->y + w->h + S > gfx_h ? gfx_h : w->y + w->h + S;
    int rw = x1 - x0, rh = y1 - y0;
    if (rw <= 0 || rh <= 0) return;
    uint32_t t0 = pit_ticks, dur = opening ? 18 : 14;
    for (;;) {
        uint32_t el = pit_ticks - t0;
        if (el > dur) el = dur;
        int t = (int)(el * 1024 / dur), e = fx_ease(opening ? t : 1024 - t);
        int sw = rw * (614 + 410 * e / 1024) / 1024, sh = rh * (614 + 410 * e / 1024) / 1024;
        int ox = x0 + (rw - sw) / 2, oy = y0 + (rh - sh) / 2;
        uint32_t al = (uint32_t)(e / 4);
        for (int y = y0; y < y1; y++) for (int x = x0; x < x1; x++) o[y * W + x] = A[y * W + x];
        if (sw > 0 && sh > 0) {
            int ustep = (rw << 16) / sw, vstep = (rh << 16) / sh;
            for (int y = 0, v = 0; y < sh; y++, v += vstep) {
                const uint32_t* src = B + (y0 + (v >> 16)) * W + x0;
                uint32_t* out = o + (oy + y) * W + ox;
                for (int x = 0, u = 0; x < sw; x++, u += ustep) out[x] = fx_mix(out[x], src[u >> 16], al);
            }
        }
        gfx_present(x0, y0, rw, rh);
        if (el >= dur) break;
    }
    inv_all();
}

// ---------------------------------------------------------------- mouse: hit testing
enum { hit_none = 0, hit_client, hit_title, hit_close, hit_max, hit_min, hit_resize };
enum { edge_l = 1, edge_r = 2, edge_t = 4, edge_b = 8 };

// returns the top-most visible window under (px, py), or -1
static int win_at(int px, int py) {
    for (int i = wm_count - 1; i >= 0; i--) {
        struct Win* w = &wins[wm_order[i]];
        if (w->desk != wm_cur || w->minimized) continue;
        if (in_rect(px, py, w->x, w->y, w->w, w->h)) return wm_order[i];
    }
    return -1;
}

static int win_hit(const struct Win* w, int px, int py, int* edges) {
    *edges = 0;
    if (!w->maxed) {
        int e = 0;
        if (px < w->x + 5) e |= edge_l;
        if (px >= w->x + w->w - 5) e |= edge_r;
        if (py < w->y + 5) e |= edge_t;
        if (py >= w->y + w->h - 5) e |= edge_b;
        if ((e & (edge_t | edge_b)) && px < w->x + 16) e |= edge_l;      // fatter corners
        if ((e & (edge_t | edge_b)) && px >= w->x + w->w - 16) e |= edge_r;
        if ((e & (edge_l | edge_r)) && py < w->y + 16) e |= edge_t;
        if ((e & (edge_l | edge_r)) && py >= w->y + w->h - 16) e |= edge_b;
        if (e) { *edges = e; return hit_resize; }
    }
    for (int i = 0; i < 3; i++) {
        int bx, by;
        btn_pos(w, i, &bx, &by);
        if (in_rect(px, py, bx, by, btn_w, btn_h)) return i == 0 ? hit_close : (i == 1 ? hit_max : hit_min);
    }
    if (py < w->y + win_border + title_h) return hit_title;
    return hit_client;
}

static int shape_for_edges(int e) {
    if (e == (edge_l | edge_t) || e == (edge_r | edge_b)) return cur_nwse;
    if (e == (edge_r | edge_t) || e == (edge_l | edge_b)) return cur_nesw;
    if (e & (edge_l | edge_r)) return cur_ew;
    return cur_ns;
}

static int cursor_shape(void) {
    if (drag == 2) return shape_for_edges(drag_edges);
    if (drag == 1 || wm_menu || my < desk_y || my >= panel_y) return cur_arrow;
    int slot = win_at(mx, my);
    if (slot >= 0) {
        int e;
        if (win_hit(&wins[slot], mx, my, &e) == hit_resize) return shape_for_edges(e);
    }
    return cur_arrow;
}

// ---------------------------------------------------------------- web browser
// one browser, so its state is global: an address bar, the page as wrapped text with clickable
// links, and a status line. pages come from http_get() (net.c); the html is boiled down to text here.
// pages load in the background (net_fetch_* in net.c) and every buffer is carved out of the free ram
// the bootloader reported, so page size is limited only by memory.
// https goes through tls (src/tls.c, bearssl). searches use duckduckgo's html version, which needs no javascript.
// pages run their javascript (src/js.c): see "javascript" after the browser.
enum { web_bar_h = 30, web_status_h = 20, web_sb_w = 14 };
#define col_link 0x1A4FB0
struct web_link { int a, b, h; };                     // text range [a, b) and the href's offset in web_hrefs
static char* web_page;   static int web_page_cap;     // raw http body
static char* web_text;   static int web_text_max;     // the page as text, '\n' between lines
static int* web_lines;   static int web_lines_cap;    // where each wrapped line starts (rebuilt on resize)
static struct web_link* web_links; static int web_links_max;
static char* web_hrefs;  static int web_hrefs_cap;
static int web_tlen, web_nlinks, web_hlen;
static int web_nlines, web_lines_cols = -1;           // -1: rebuild the line index
static int web_loading = 0;                           // fetching in the background: 1 a page, 2 an image, 3 a script, 4 a stylesheet
// images: a '\1' line in web_text, loaded one by one after the page, decoded into web_pool
// shortcut: jpeg and png only; gif, webp and svg show their alt text
enum { web_imgs_max = 512 };
static struct { int at, src, alt, w, h, state; uint32_t* px; } web_imgs[web_imgs_max];   // state: 0 to load, 1 shown, 2 failed
static int web_nimgs, web_img_next;
static uint8_t* web_pool; static uint32_t web_pool_cap, web_pool_used;
static char web_img_url[256], web_pending[256];       // web_pending: a page asked for while an image loads
static char web_fetch_url[256];
static uint32_t web_last_got, web_last_shown;
static char web_title[32];
static char web_cur[256];                             // address of the page shown
static char web_addr[256];                            // the address bar
static int web_alen, web_sel;                         // web_sel: the bar is selected, typing replaces it
static char web_status[96];
static int web_scroll;                                // first text line shown
static char web_hist[16][256], web_fwd[16][256];      // pages behind and ahead of this one
static int web_hn, web_fn;
static int web_finding, web_find_at, web_find_len; static char web_find[64];   // ctrl+f: the words, and the match shown
static int web_row_off[160], web_row_len[160], web_row_x[160], web_row_cw[160], web_rows;   // what draw_web put on each row (for clicks)

// styling: one byte of flags per text character, plus colour spans. comes from tags (h1-h6, b, i,
// center, font color, align=) and inline style="" (color, text-align, font-weight, font-style).
// <style> blocks add rules (web_css_load); they go through the same property code as style="".
enum { s_bold = 1, s_big = 2, s_center = 4, s_ital = 8 };
static uint8_t* web_sty;                              // web_text_max bytes, parallel to web_text
static struct web_link* web_colr; static int web_colr_max, web_ncolr;   // [a, b) drawn in colour h
static struct { char tag[12]; uint8_t flags; uint32_t rgb; } web_stk[48];  // open styling tags. flags: s_* to turn on, and << 4 to turn off (rgb 0: none)
static int web_nstk;
static uint8_t web_cur_sty;
static uint32_t web_cur_rgb;                          // 0: default black

// forms: each control is a run of '\2' characters in web_text (so it wraps and clicks like text),
// drawn as a box over that run. values live in web_fval; names / options / actions in web_hrefs.
// shortcut: textareas are one line, the caret sits at the end of a field, no file uploads or reset
enum { f_text, f_pass, f_area, f_check, f_radio, f_select, f_submit, f_button, f_hidden };
enum { web_ctls_max = 256, web_forms_max = 64, web_fval_len = 200 };
static struct { int a, b, type, form, name, val, nopt, opt0, sel, checked, src; } web_ctls[web_ctls_max];   // src: its tag in web_doc
static int web_nctls, web_focus = -1;                 // web_focus: the control typed into, -1 = address bar
static struct { int action, post, src; } web_forms[web_forms_max];
static int web_nforms, web_form_cur = -1;
static char web_fval[web_ctls_max][web_fval_len];
static char web_body[1024];                           // a form post waiting to be sent
static int web_body_on;

// javascript state that rendering fills in (the rest is with the javascript code, after the browser)
static int web_js_on, web_js_dirty, web_again, web_tag_at = -1;   // web_tag_at: the tag being rendered (its '<' in web_doc)
enum { web_scr_max = 256, web_spans_max = 4096, web_el_max = 2048, web_timers_max = 128, web_log_cap = 16384, web_ls_cap = 32768 };
struct web_js_tables {                                // carved from free ram with the other browser buffers
    struct { int tag, a, b, end, src; } scr[web_scr_max];    // scripts not run yet, in page order: content [a, b)
    struct { int tag, a, b; } spans[web_spans_max];          // elements with an id: their text [a, b), for clicks
    struct { char nm[16]; int span; } ostk[256];             // tags open while rendering
    char el_id[web_el_max][48];                              // element handles: the id that finds their element
    JsVal el_obj[web_el_max];
    struct { int id; uint32_t due, every; JsVal fn, arg; } timers[web_timers_max];
    struct { uint32_t hash; int st, w, h; uint32_t* px; } img_keep[web_imgs_max];   // kept over a new render
    struct { char name[48]; int type, checked, sel; char val[web_fval_len]; } ctl_keep[web_ctls_max];
    char log[web_log_cap];                                   // console output, for about:console
    char ls[web_ls_cap];                                     // localStorage: "key\0value\0" pairs
    char scratch[64 * 1024];
};
static struct web_js_tables* wj;
static int web_nscr, web_nspans, web_nostk, web_void_span = -1;
static char* web_doc; static int web_doc_cap, web_doc_len;   // the page's html, as scripts changed it
static uint8_t* web_jsmem; static uint32_t web_jsmem_size;
void* memmove(void* d, const void* s, size_t n);
static int web_flag(const char* a, int n, const char* name);
static int web_has(const char* s, const char* x) {    // x somewhere in s
    for (int l = (int)strlen(x); *s; s++) if (!memcmp(s, x, (uint32_t)l)) return 1;
    return 0;
}
static void web_rerender(void);
static void web_js_after(void);
static void web_js_run(void);
static void web_js_start(int len);
static void web_js_timers(void);
static void web_js_err(void);
static void web_log(const char* s, int n);
static void web_show_console(void);
static const char* const web_void_tags[] = { "br", "hr", "img", "input", "meta", "link", "area", "base", "col", "embed", "param", "source", "track", "wbr", 0 };

static int web_last(void) { return web_tlen ? web_text[web_tlen - 1] : '\n'; }
static void web_raw(char c) {
    if (web_tlen >= web_text_max - 1) return;
    uint32_t open = web_ncolr && web_colr[web_ncolr - 1].b == -1 ? (uint32_t)web_colr[web_ncolr - 1].h : 0;
    if (web_cur_rgb != open) {                        // colour changed: close the open span, maybe start one
        if (open) web_colr[web_ncolr - 1].b = web_tlen;
        if (web_cur_rgb && web_ncolr < web_colr_max) { web_colr[web_ncolr].a = web_tlen; web_colr[web_ncolr].b = -1; web_colr[web_ncolr++].h = (int)web_cur_rgb; }
    }
    web_sty[web_tlen] = web_cur_sty;
    web_text[web_tlen++] = c;
}

static int lc(int c);
static int web_attr(const char* a, int n, const char* name, char* out, int max);
static int web_is(const char* t, const char* const* list);
static int web_num(const char* s);
static void web_resolve(const char* href, char* out);

static void web_restyle(void) {
    web_cur_sty = 0; web_cur_rgb = 0;
    for (int i = 0; i < web_nstk; i++) { web_cur_sty = (uint8_t)((web_cur_sty & ~(web_stk[i].flags >> 4)) | (web_stk[i].flags & 15)); if (web_stk[i].rgb) web_cur_rgb = web_stk[i].rgb; }
}

// "#rgb", "#rrggbb" or a basic colour name -> 0xRRGGBB; 0 = unknown, or too light to read on white
static uint32_t web_color(const char* v) {
    static const struct { const char* n; uint32_t c; } names[] = {
        { "black", 0x000001 }, { "red", 0xC00000 }, { "green", 0x008000 }, { "blue", 0x0000E0 }, { "navy", 0x000080 },
        { "maroon", 0x800000 }, { "purple", 0x800080 }, { "teal", 0x008080 }, { "gray", 0x808080 }, { "grey", 0x808080 },
        { "olive", 0x808000 }, { "orange", 0xD07000 }, { "brown", 0x8B4513 }, { "darkred", 0x8B0000 },
        { "darkgreen", 0x006400 }, { "darkblue", 0x00008B },
    };
    while (*v == ' ') v++;
    uint32_t c = 0;
    if (*v == '#') {
        int n = 0, d[6];
        for (v++; n < 6 && ((*v >= '0' && *v <= '9') || (lc(*v) >= 'a' && lc(*v) <= 'f')); v++) d[n++] = *v <= '9' ? *v - '0' : lc(*v) - 87;
        if (n == 3) c = (uint32_t)(d[0] * 17) << 16 | (uint32_t)(d[1] * 17) << 8 | (uint32_t)(d[2] * 17);
        else if (n == 6) c = (uint32_t)(d[0] << 20 | d[1] << 16 | d[2] << 12 | d[3] << 8 | d[4] << 4 | d[5]);
        else return 0;
    } else if (lc(v[0]) == 'r' && lc(v[1]) == 'g' && lc(v[2]) == 'b') {   // rgb(1, 2, 3) or rgba(1, 2, 3, .5)
        for (int i = 0; i < 3; i++) {
            while (*v && *v != ';' && (*v < '0' || *v > '9')) v++;
            int d = web_num(v);
            c = c << 8 | (uint32_t)(d > 255 ? 255 : d);
            while (*v >= '0' && *v <= '9') v++;
        }
    } else {
        for (int i = 0; i < (int)(sizeof names / sizeof names[0]); i++) {
            int k = 0;
            while (names[i].n[k] && names[i].n[k] == lc(v[k])) k++;
            if (!names[i].n[k] && !((lc(v[k]) >= 'a' && lc(v[k]) <= 'z'))) { c = names[i].c; break; }
        }
    }
    if (((c >> 16) * 3 + ((c >> 8) & 255) * 6 + (c & 255)) / 10 > 190) return 0;   // white-ish text, made for a dark page
    return c ? c : 0x000001;                          // pure black still counts as a colour (overrides a parent)
}

// stylesheets: rules from the page's linked .css files, then its <style> blocks. a selector is up to four
// parts, each a tag, .classes, #id or a mix (p.note), joined by a space (inside) or > (directly inside).
// the most specific rule wins, then the later one, and style="" wins over all. only the properties the
// page can show are kept. @media blocks count when they are for a screen about 900 px wide.
// shortcut: rules with + ~ [attr] or a pseudo-class are skipped, !important lifts its whole rule, and "a b"
// tries only the nearest a; go further if sites need it.
enum { web_css_max = 3000, web_css_txt_max = 160 * 1024, web_anc_max = 128, web_sheets_max = 8 };
struct web_css_part { int tag, cls, id, child; };     // strings in web_css_txt (0 = any); child: > before the part to its right
static struct { struct web_css_part p[4]; int n, spec, a, b; } web_css[web_css_max];   // p[0]: the element. declarations: [a, b)
static char web_css_txt[web_css_txt_max];             // [0] is the empty string
static int web_ncss, web_css_len = 1, web_css_n0, web_css_len0 = 1;   // n0, len0: how much of it is from linked files
static struct { char tag[16], cls[256], id[48]; } web_anc[web_anc_max];   // the open elements around the tag being rendered
static int web_nanc;
static char web_sheets[web_sheets_max][256];          // linked stylesheets, loaded one by one after the page (web_poll)
static int web_nsheets, web_sheet_next;

static int web_css_str(const char* p, int n) {        // keeps a string: its place, 0 = no room
    if (web_css_len + n + 1 > web_css_txt_max) return 0;
    int at = web_css_len;
    memcpy(web_css_txt + at, p, (uint32_t)n); web_css_txt[at + n] = 0;
    web_css_len += n + 1;
    return at;
}
static int web_css_one(const char* p, int n, struct web_css_part* o, int* spec) {   // one part, lower case. 0 = can't
    int i = 0;
    o->tag = o->cls = o->id = 0;
    if (i < n && p[i] == '*') i++;
    while (i < n && ((p[i] >= 'a' && p[i] <= 'z') || (p[i] >= '0' && p[i] <= '9'))) i++;
    if (i > 15) return 0;
    if (i && p[0] != '*') { if (!(o->tag = web_css_str(p, i))) return 0; *spec += 1; }
    char cls[96]; int cn = 0;
    while (i < n) {
        char kind = p[i++];
        int a = i;
        while (i < n && ((p[i] >= 'a' && p[i] <= 'z') || (p[i] >= '0' && p[i] <= '9') || p[i] == '-' || p[i] == '_')) i++;
        if (i == a || (kind != '.' && kind != '#')) return 0;   // a pseudo-class, [attr], \escape...
        if (kind == '#') { if (o->id || !(o->id = web_css_str(p + a, i - a))) return 0; *spec += 100; continue; }
        if (cn + i - a + 2 > (int)sizeof cls) return 0;
        if (cn) cls[cn++] = ' ';
        memcpy(cls + cn, p + a, (uint32_t)(i - a)); cn += i - a;
        *spec += 10;
    }
    return !cn || (o->cls = web_css_str(cls, cn)) != 0;
}
static int web_css_ws(char c) { return c == ' ' || c == '\n' || c == '\r' || c == '\t'; }
static void web_css_sel(const char* s, int n, int a, int b, int spec) {   // adds the rule "s { [a, b) }"
    char low[160];
    int from[4], to[4], child[4], k = 0, gt = 0;
    while (n && web_css_ws(*s)) { s++; n--; }
    if (!n || n >= (int)sizeof low || web_ncss >= web_css_max) return;
    for (int i = 0; i < n; i++) low[i] = (char)lc(s[i]);
    for (int i = 0; i < n; ) {
        if (web_css_ws(low[i])) { i++; continue; }
        if (low[i] == '>') { gt = 1; i++; continue; }
        if (k == 4) return;
        from[k] = i;
        while (i < n && !web_css_ws(low[i]) && low[i] != '>') i++;
        to[k] = i; child[k++] = gt; gt = 0;
    }
    if (!k) return;
    int keep = web_css_len;
    for (int i = 0; i < k; i++) {                     // right to left: the element first
        int j = k - 1 - i;
        struct web_css_part* o = &web_css[web_ncss].p[i];
        if (!web_css_one(low + from[j], to[j] - from[j], o, &spec)) { web_css_len = keep; return; }
        o->child = i ? child[j + 1] : 0;
    }
    web_css[web_ncss].n = k; web_css[web_ncss].spec = spec; web_css[web_ncss].a = a; web_css[web_ncss++].b = b;
}
// the declarations of one rule that the page can show, as "name:value;" in web_css_txt. 0 = none
static int web_css_decls(const char* s, int n, int* a, int* b, int* imp) {
    static const char* const known[] = { "color", "text-align", "font-weight", "font-style", "display", "visibility", 0 };
    *a = web_css_len; *imp = 0;
    for (int i = 0; i < n; i++) {
        while (i < n && web_css_ws(s[i])) i++;
        char nm[16], v[48]; int k = 0, l = 0;
        while (i < n && s[i] != ':' && s[i] != ';') { if (k < 15 && !web_css_ws(s[i])) nm[k++] = (char)lc(s[i]); i++; }
        nm[k] = 0;
        if (i >= n || s[i] == ';') continue;
        i++;
        while (i < n && web_css_ws(s[i])) i++;
        while (i < n && s[i] != ';') { if (s[i] == '!') *imp = 1; if (!*imp && l < 47) v[l++] = web_css_ws(s[i]) ? ' ' : (char)lc(s[i]); i++; }
        if (!web_is(nm, known) || web_css_len + k + l + 3 > web_css_txt_max) continue;
        memcpy(web_css_txt + web_css_len, nm, (uint32_t)k); web_css_len += k; web_css_txt[web_css_len++] = ':';
        memcpy(web_css_txt + web_css_len, v, (uint32_t)l); web_css_len += l; web_css_txt[web_css_len++] = ';';
    }
    *b = web_css_len;
    return *b > *a;
}
static int web_css_media(const char* s, int n) {      // does "@media ..." count here?
    static const char* const no[] = { "print", "speech", "max-", "not ", "prefers", "hover", "pointer", "height", "orientation", "resolution", "<", ">", 0 };
    char t[160]; int k = 0;
    if (n < 6 || n >= (int)sizeof t) return 0;
    for (int i = 0; i < n; i++) t[k++] = (char)lc(s[i]);
    t[k] = 0;
    if (memcmp(t, "@media", 6)) return 0;
    for (int i = 0; no[i]; i++) if (web_has(t, no[i])) return 0;
    for (int i = 0; i + 9 < k; i++) if (!memcmp(t + i, "min-width", 9)) {
        for (i += 9; t[i] == ' ' || t[i] == ':'; ) i++;
        int v = web_num(t + i);
        while ((t[i] >= '0' && t[i] <= '9') || t[i] == '.') i++;
        if ((t[i] == 'p' ? v : v * 16) > 900) return 0;   // px, else em / rem
    }
    return 1;
}
static void web_css_block(const char* s, int n) {    // the text of one stylesheet
    int i = 0;
    while (i < n) {
        while (i < n && (web_css_ws(s[i]) || s[i] == '}')) i++;
        if (i + 1 < n && s[i] == '/' && s[i + 1] == '*') {   // a comment
            for (i += 2; i + 1 < n && !(s[i] == '*' && s[i + 1] == '/'); i++) {}
            i += 2;
            continue;
        }
        if (i + 1 < n && s[i] == '<' && s[i + 1] == '!') { i += 4; continue; }   // <!-- around old stylesheets
        if (i + 2 < n && s[i] == '-' && s[i + 1] == '-' && s[i + 2] == '>') { i += 3; continue; }
        int sa = i, depth = 1;
        while (i < n && s[i] != '{' && s[i] != ';') i++;
        if (i >= n) return;
        int se = i;
        if (s[i] == ';') { i++; continue; }           // @import ...;
        int da = ++i;
        for (; i < n && depth; i++) { if (s[i] == '{') depth++; else if (s[i] == '}') depth--; }
        int de = depth ? n : i - 1, a, b, imp, keep = web_css_len;
        if (s[sa] == '@') { if (web_css_media(s + sa, se - sa)) web_css_block(s + da, de - da); continue; }   // other @rules: skipped
        if (!web_css_decls(s + da, de - da, &a, &b, &imp)) { web_css_len = keep; continue; }
        for (int x = sa; x < se; ) {                  // each selector of a comma list
            int y = x; while (y < se && s[y] != ',') y++;
            web_css_sel(s + x, y - x, a, b, imp ? 1000 : 0);
            x = y + 1;
        }
    }
}
static void web_css_load(const char* s, int n) {      // every <style> block of the page, in order
    web_ncss = web_css_n0; web_css_len = web_css_len0;
    for (int i = 0; i + 7 < n; i++) {
        if (s[i] != '<' || lc(s[i + 1]) != 's' || lc(s[i + 2]) != 't' || lc(s[i + 3]) != 'y' || lc(s[i + 4]) != 'l' || lc(s[i + 5]) != 'e') continue;
        if (s[i + 6] != '>' && s[i + 6] != ' ' && s[i + 6] != '\n' && s[i + 6] != '\t') continue;
        int a = i + 6;
        while (a < n && s[a] != '>') a++;
        int b = ++a;
        while (b + 7 < n && !(s[b] == '<' && s[b + 1] == '/' && lc(s[b + 2]) == 's' && lc(s[b + 3]) == 't' && lc(s[b + 4]) == 'y')) b++;
        if (b + 7 >= n) return;
        web_css_block(s + a, b - a);
        i = b;
    }
}
static void web_css_reset(void) { web_css_n0 = 0; web_css_len0 = 1; web_nsheets = web_sheet_next = 0; }   // a new page
static void web_css_linked(char* s, int n) {          // a linked stylesheet arrived: its rules go before the page's own
    int k = 0;
    for (int i = 0; i < n; i++) {                     // without its comments
        if (s[i] == '/' && i + 1 < n && s[i + 1] == '*') { for (i += 2; i + 1 < n && !(s[i] == '*' && s[i + 1] == '/'); i++) {} i++; continue; }
        s[k++] = s[i];
    }
    web_ncss = web_css_n0; web_css_len = web_css_len0;
    web_css_block(s, k);
    web_css_n0 = web_ncss; web_css_len0 = web_css_len;
}
static void web_css_link(const char* a, int an) {     // a <link> tag: remember it if it is a stylesheet for screens
    char v[256], to[256];
    if (!web_attr(a, an, "rel", v, sizeof v)) return;
    for (int i = 0; v[i]; i++) v[i] = (char)lc(v[i]);
    if (!web_has(v, "stylesheet") || web_has(v, "alternate")) return;
    if (web_attr(a, an, "media", v, sizeof v)) { for (int i = 0; v[i]; i++) v[i] = (char)lc(v[i]); if (web_has(v, "print") || web_has(v, "max-") || web_has(v, "prefers")) return; }
    if (web_nsheets == web_sheets_max || !web_attr(a, an, "href", v, sizeof v)) return;
    web_resolve(v, to);
    if (!to[0]) return;
    for (int i = 0; i < web_nsheets; i++) if (!strcmp(web_sheets[i], to)) return;   // known: the page is only being drawn again
    strcpy(web_sheets[web_nsheets++], to);
}

static int web_has_word(const char* list, const char* w, int wl) {   // w is one of the space-separated words of list
    for (const char* p = list; *p; ) {
        while (*p == ' ') p++;
        const char* e = p; while (*e && *e != ' ') e++;
        if (e - p == wl && !memcmp(p, w, (uint32_t)wl)) return 1;
        p = e;
    }
    return 0;
}
static int web_css_fits(const struct web_css_part* r, const char* tag, const char* cls, const char* id) {
    if (r->tag && strcmp(web_css_txt + r->tag, tag)) return 0;
    if (r->id && strcmp(web_css_txt + r->id, id)) return 0;
    for (const char* w = web_css_txt + r->cls; *w; ) {   // every class it names
        int l = 0; while (w[l] && w[l] != ' ') l++;
        if (!web_has_word(cls, w, l)) return 0;
        w += l; if (*w) w++;
    }
    return 1;
}
static void web_low_attr(const char* a, int an, const char* name, char* out, int max) {
    if (!web_attr(a, an, name, out, max)) out[0] = 0;
    for (int i = 0; out[i]; i++) out[i] = web_css_ws(out[i]) ? ' ' : (char)lc(out[i]);
}
// the open elements, for "a b" and "a > b" rules: called after a tag's own style was looked up
static void web_anc_tag(const char* t, int close, const char* a, int an) {
    if (close) { for (int i = web_nanc - 1; i >= 0; i--) if (!strcmp(web_anc[i].tag, t)) { web_nanc = i; break; } return; }
    if (web_is(t, web_void_tags) || web_is(t, (const char* const[]){ "textarea", "button", "select", "option", 0 })) return;
    if (web_nanc && !strcmp(web_anc[web_nanc - 1].tag, t) && web_is(t, (const char* const[]){ "p", "li", "td", "th", "tr", "dt", "dd", 0 })) web_nanc--;   // the last one was never closed
    if (web_nanc == web_anc_max) return;
    strcpy(web_anc[web_nanc].tag, t);
    web_low_attr(a, an, "class", web_anc[web_nanc].cls, sizeof web_anc[0].cls);
    web_low_attr(a, an, "id", web_anc[web_nanc].id, sizeof web_anc[0].id);
    web_nanc++;
}
// the declarations that apply to this tag: matching stylesheet rules, weakest first, then style="". 0 if none
static int web_style_of(const char* t, const char* a, int an, char* out, int max) {
    static char cls[256], id[48];
    int hit[48], nh = 0, n = 0;
    web_low_attr(a, an, "class", cls, sizeof cls);
    web_low_attr(a, an, "id", id, sizeof id);
    for (int r = 0; r < web_ncss && nh < 48; r++) {
        if (!web_css_fits(&web_css[r].p[0], t, cls, id)) continue;
        int up = web_nanc, k = 1;
        for (; k < web_css[r].n; k++) {
            const struct web_css_part* q = &web_css[r].p[k];
            do up--; while (up >= 0 && !q->child && !web_css_fits(q, web_anc[up].tag, web_anc[up].cls, web_anc[up].id));
            if (up < 0 || (q->child && !web_css_fits(q, web_anc[up].tag, web_anc[up].cls, web_anc[up].id))) break;
        }
        if (k < web_css[r].n) continue;
        int j = nh++;
        for (; j > 0 && web_css[hit[j - 1]].spec > web_css[r].spec; j--) hit[j] = hit[j - 1];
        hit[j] = r;
    }
    out[0] = 0;
    for (int j = 0; j < nh; j++) {
        int l = web_css[hit[j]].b - web_css[hit[j]].a;
        if (n + l + 1 >= max) break;
        memcpy(out + n, web_css_txt + web_css[hit[j]].a, (uint32_t)l); n += l;
    }
    out[n] = 0;
    if (n + 2 < max && web_attr(a, an, "style", out + n, max - n - 1)) { n += (int)strlen(out + n); out[n++] = ';'; out[n] = 0; }
    return n > 0;
}

static void web_flag_set(uint8_t* f, int s, int on) { *f = (uint8_t)((*f & ~(s | s << 4)) | (on ? s : s << 4)); }
// what a tag's attributes ask for: align=center, color=, style="..." and stylesheet rules
static void web_tag_style(const char* t, const char* a, int an, uint8_t* flags, uint32_t* rgb) {
    static char v[2048];
    int block = web_is(t, (const char* const[]){ "p", "div", "section", "article", "main", "header", "footer", "ul", "ol", "li", "td", "blockquote", "h1", "h2", "h3", "h4", "h5", "h6", "center", "table", 0 });
    if (block && web_attr(a, an, "align", v, sizeof v) && lc(v[0]) == 'c') *flags |= s_center;
    if (web_attr(a, an, "color", v, sizeof v)) *rgb = web_color(v);
    if (!web_style_of(t, a, an, v, sizeof v)) return;
    for (int i = 0; v[i]; i++) v[i] = (char)lc(v[i]);
    for (int i = 0; v[i]; i++) {
        const char* r = v + i;
        if (!memcmp(r, "color", 5) && (i == 0 || v[i - 1] == ';' || v[i - 1] == ' ')) {
            const char* c = r + 5; while (*c == ' ') c++;
            if (*c == ':') *rgb = web_color(c + 1);
        }
        if (block && !memcmp(r, "text-align", 10)) { const char* c = r + 10; while (*c == ' ' || *c == ':') c++; if (memcmp(c, "inherit", 7)) web_flag_set(flags, s_center, !memcmp(c, "center", 6)); }
        if (!memcmp(r, "font-weight", 11)) { const char* c = r + 11; while (*c == ' ' || *c == ':') c++; if (memcmp(c, "inherit", 7)) web_flag_set(flags, s_bold, !memcmp(c, "bold", 4) || (*c >= '6' && *c <= '9')); }
        if (!memcmp(r, "font-style", 10)) { const char* c = r + 10; while (*c == ' ' || *c == ':') c++; if (memcmp(c, "inherit", 7)) web_flag_set(flags, s_ital, !memcmp(c, "italic", 6)); }
    }
}

// opening / closing tags that style what's inside them
static void web_style_tag(const char* t, int close, const char* a, int an) {
    static const char* const styled[] = { "b", "strong", "i", "em", "cite", "h1", "h2", "h3", "h4", "h5", "h6", "th",
                                          "center", "font", "p", "div", "span", "td", "table", "blockquote",
                                          "section", "article", "main", "header", "footer", "aside", "nav", "label", "small", "code", "ul", "ol", "li", 0 };
    if (web_is(t, (const char* const[]){ "p", "div", "h1", "h2", "h3", "h4", "h5", "h6", "li", "table", "tr", "ul", "ol", 0 }))
        while (web_nstk && !strcmp(web_stk[web_nstk - 1].tag, "p")) web_nstk--;   // a block ends an unclosed <p>
    if (!web_is(t, styled)) { web_restyle(); return; }
    if (!close && web_nstk && !strcmp(t, "li") && !strcmp(web_stk[web_nstk - 1].tag, "li")) web_nstk--;   // and <li> an unclosed <li>
    if (close) {
        for (int i = web_nstk - 1; i >= 0; i--) if (!strcmp(web_stk[i].tag, t)) { web_nstk = i; break; }
    } else if (web_nstk < 48) {
        uint8_t f = 0; uint32_t rgb = 0;
        if (!strcmp(t, "b") || !strcmp(t, "strong") || !strcmp(t, "th") || (t[0] == 'h' && t[1] >= '3' && t[1] <= '6')) f |= s_bold;
        if (!strcmp(t, "h1")) f |= s_big | s_bold;
        if (!strcmp(t, "h2")) f |= s_big;
        if (!strcmp(t, "i") || !strcmp(t, "em") || !strcmp(t, "cite")) f |= s_ital;
        if (!strcmp(t, "center")) f |= s_center;
        web_tag_style(t, a, an, &f, &rgb);
        int k = 0;
        while (t[k] && k < 11) { web_stk[web_nstk].tag[k] = t[k]; k++; }
        web_stk[web_nstk].tag[k] = 0;
        web_stk[web_nstk].flags = f; web_stk[web_nstk++].rgb = rgb;
    }
    web_restyle();
}
static void web_put(char c) {
    if (c == ' ' && (web_last() == ' ' || web_last() == '\n')) return;   // html collapses white space
    web_raw(c);
}
static void web_puts(const char* s) { while (*s) web_put(*s++); }
static void web_nl(int blank) {                       // end the line; blank: and leave an empty one
    while (web_tlen && web_text[web_tlen - 1] == ' ') web_tlen--;
    if (!web_tlen) return;
    if (web_last() != '\n') web_raw('\n');
    if (blank && web_tlen >= 2 && web_text[web_tlen - 2] != '\n') web_raw('\n');
}

// unicode the font lacks -> something readable
static void web_uni(uint32_t cp) {
    if (cp < 128) { if (cp >= 32) web_put((char)cp); else if (cp == '\n' || cp == '\t') web_put(' '); return; }
    if (cp == 0xA0) web_put(' ');
    else if (cp == 0x2018 || cp == 0x2019 || cp == 0xB4) web_put('\'');
    else if (cp == 0x201C || cp == 0x201D || cp == 0xAB || cp == 0xBB) web_put('"');
    else if (cp == 0x2013 || cp == 0x2014 || cp == 0x2212) web_put('-');
    else if (cp == 0x2026) web_puts("...");
    else if (cp == 0xA9) web_puts("(c)");
    else if (cp == 0x2022 || cp == 0xB7) web_put('*');
    else if (cp >= 0xC0 && cp <= 0xFF) web_put("AAAAAAACEEEEIIIIDNOOOOOxOUUUUYPsaaaaaaaceeeeiiiidnooooo/ouuuuypy"[cp - 0xC0]);
    else web_put('?');
}

static int lc(int c) { return c >= 'A' && c <= 'Z' ? c + 32 : c; }

// &name; or &#123; at s (s[0] == '&'): the code point, and *used = bytes eaten. -1 = not an entity
static int web_entity(const char* s, int n, int* used) {
    static const struct { const char* name; int cp; } ents[] = {
        { "amp", '&' }, { "lt", '<' }, { "gt", '>' }, { "quot", '"' }, { "apos", '\'' }, { "nbsp", 0xA0 },
        { "mdash", 0x2014 }, { "ndash", 0x2013 }, { "hellip", 0x2026 }, { "rsquo", 0x2019 }, { "lsquo", 0x2018 },
        { "ldquo", 0x201C }, { "rdquo", 0x201D }, { "copy", 0xA9 }, { "middot", 0xB7 }, { "bull", 0x2022 },
        { "laquo", 0xAB }, { "raquo", 0xBB },
    };
    int e = 1;
    while (e < n && e < 10 && s[e] != ';' && s[e] != '<' && s[e] != ' ') e++;
    if (e >= n || s[e] != ';') return -1;
    *used = e + 1;
    if (s[1] == '#') {
        int cp = 0, hex = (s[2] == 'x' || s[2] == 'X');
        for (int i = hex ? 3 : 2; i < e; i++) {
            int c = lc(s[i]), d = c >= '0' && c <= '9' ? c - '0' : (hex && c >= 'a' && c <= 'f') ? c - 87 : -1;
            if (d < 0) return -1;
            cp = cp * (hex ? 16 : 10) + d;
        }
        return cp;
    }
    for (int i = 0; i < (int)(sizeof ents / sizeof ents[0]); i++) {
        int k = 0;
        while (ents[i].name[k] && ents[i].name[k] == s[1 + k]) k++;
        if (!ents[i].name[k] && 1 + k == e) return ents[i].cp;
    }
    return -1;
}

// value of attribute `name` inside a tag's attribute text, entities decoded. 0 = not there
static int web_attr(const char* a, int n, const char* name, char* out, int max) {
    int nl = (int)strlen(name);
    for (int i = 0; i + nl < n; i++) {
        if (i && a[i - 1] != ' ' && a[i - 1] != '\t' && a[i - 1] != '\n' && a[i - 1] != '"' && a[i - 1] != '\'') continue;
        int k = 0;
        while (k < nl && lc(a[i + k]) == name[k]) k++;
        if (k < nl) continue;
        int j = i + nl;
        while (j < n && a[j] == ' ') j++;
        if (j >= n || a[j] != '=') continue;
        j++;
        while (j < n && a[j] == ' ') j++;
        char q = (j < n && (a[j] == '"' || a[j] == '\'')) ? a[j++] : 0;
        int o = 0;
        while (j < n && o < max - 1 && (q ? a[j] != q : (a[j] != ' ' && a[j] != '>'))) {
            int used, cp = a[j] == '&' ? web_entity(a + j, n - j, &used) : -1;
            if (cp > 0) { out[o++] = cp < 128 ? (char)cp : (cp >= 0xC0 && cp <= 0xFF) ? "AAAAAAACEEEEIIIIDNOOOOOxOUUUUYPsaaaaaaaceeeeiiiidnooooo/ouuuuypy"[cp - 0xC0] : '?'; j += used; }
            else if ((uint8_t)a[j] >= 0x80) { if ((uint8_t)a[j] >= 0xC0) out[o++] = '?'; j++; }   // utf-8: one '?' per letter
            else out[o++] = a[j++];
        }
        out[o] = 0;
        return 1;
    }
    return 0;
}

static int web_num(const char* s) { int v = 0; while (*s >= '0' && *s <= '9' && v < 100000) v = v * 10 + *s++ - '0'; return v; }

static int web_is(const char* t, const char* const* list) {
    for (int i = 0; list[i]; i++) if (!strcmp(t, list[i])) return 1;
    return 0;
}

// skips to just after "</name" ... ">" (case-insensitive)
// pages with scripts: elements with an id get a span of text (what a click on them hits)
static void web_el_open(const char* t, const char* a, int an) {
    char id[4];
    int sp = -1;
    if (web_attr(a, an, "id", id, sizeof id) && web_nspans < web_spans_max) {
        sp = web_nspans++;
        wj->spans[sp].tag = web_tag_at; wj->spans[sp].a = wj->spans[sp].b = web_tlen;
    }
    if (web_is(t, web_void_tags) || web_is(t, (const char* const[]){ "textarea", "button", "select", 0 })) { web_void_span = sp; return; }
    if (web_nostk < 256) {
        int k = 0;
        while (t[k] && k < 15) { wj->ostk[web_nostk].nm[k] = t[k]; k++; }
        wj->ostk[web_nostk].nm[k] = 0;
        wj->ostk[web_nostk++].span = sp;
    }
}
static void web_el_void(void) { if (web_void_span >= 0) wj->spans[web_void_span].b = web_tlen; web_void_span = -1; }
static void web_el_close(const char* t) {
    for (int i = web_nostk - 1; i >= 0; i--) {
        if (strcmp(wj->ostk[i].nm, t)) continue;
        while (web_nostk > i) { int sp = wj->ostk[--web_nostk].span; if (sp >= 0) wj->spans[sp].b = web_tlen; }
        return;
    }
}
// hidden by its attributes or the stylesheet: hidden, display: none or visibility: hidden (the last one wins)
static int web_hidden(const char* t, const char* a, int an) {
    static char v[2048];
    if (web_flag(a, an, "hidden")) return 1;
    if (!strcmp(t, "body") || !strcmp(t, "html")) return 0;   // hidden until scripts finish: show it anyway
    if (!web_style_of(t, a, an, v, sizeof v)) return 0;
    int k = 0;
    for (int i = 0; v[i]; i++) if (v[i] != ' ') v[k++] = (char)lc(v[i]);
    v[k] = 0;
    int hid = 0;
    for (int i = 0; v[i]; i++) {
        if (!memcmp(v + i, "display:", 8) && (i == 0 || v[i - 1] == ';')) hid = !memcmp(v + i + 8, "none", 4);
        if (!memcmp(v + i, "visibility:", 11) && (i == 0 || v[i - 1] == ';')) hid = !memcmp(v + i + 11, "hidden", 6);
    }
    return hid;
}
static int web_skip_to_end(const char* s, int n, int i, const char* name);
// just past the close tag that ends the element whose start tag ended at i (same-name tags nest); i if none
static int web_match_close(const char* s, int n, int i, const char* t) {
    int tl = (int)strlen(t), depth = 1;
    for (int j = i; j + tl + 2 < n; j++) {
        if (s[j] != '<') continue;
        int c = s[j + 1] == '/', k = 0;
        while (k < tl && lc(s[j + 1 + c + k]) == t[k]) k++;
        char after = s[j + 1 + c + tl];
        if (k < tl || (after >= 'a' && after <= 'z') || (after >= 'A' && after <= 'Z') || (after >= '0' && after <= '9')) continue;
        if (!c) depth++;
        else if (--depth == 0) { while (j < n && s[j] != '>') j++; return j + 1; }
    }
    return i;
}

static int web_skip_to_end(const char* s, int n, int i, const char* name) {
    int nl = (int)strlen(name);
    for (; i + nl + 2 < n; i++) {
        if (s[i] != '<' || s[i + 1] != '/') continue;
        int k = 0;
        while (k < nl && lc(s[i + 2 + k]) == name[k]) k++;
        if (k == nl) { while (i < n && s[i] != '>') i++; return i + 1; }
    }
    return n;
}

// a bare attribute like `checked` or `selected` (with or without a value)
static int web_flag(const char* a, int n, const char* name) {
    int nl = (int)strlen(name);
    for (int i = 0; i + nl <= n; i++) {
        if (i && a[i - 1] != ' ' && a[i - 1] != '\t' && a[i - 1] != '\n') continue;
        int k = 0;
        while (k < nl && lc(a[i + k]) == name[k]) k++;
        if (k == nl && (i + nl == n || a[i + nl] == ' ' || a[i + nl] == '=' || a[i + nl] == '/' || a[i + nl] == '>')) return 1;
    }
    return 0;
}

static int web_hstr(const char* str) {                // copies str into web_hrefs: its offset (-1 = no room)
    int l = (int)strlen(str);
    if (web_hlen + l + 1 >= web_hrefs_cap) return -1;
    strcpy(web_hrefs + web_hlen, str);
    web_hlen += l + 1;
    return web_hlen - l - 1;
}

// a new form control, `width` characters wide in the text. -1 = too many
static int web_ctl_add(int type, const char* name, const char* val, int width) {
    if (web_nctls >= web_ctls_max) return -1;
    int k = web_nctls, nm = web_hstr(name);
    if (nm < 0) return -1;
    web_nctls++;
    web_ctls[k].type = type; web_ctls[k].form = web_form_cur; web_ctls[k].name = nm;
    web_ctls[k].val = k; web_ctls[k].nopt = web_ctls[k].sel = web_ctls[k].checked = 0;
    web_ctls[k].opt0 = -1;                            // a <button>'s label, or a select's options
    web_ctls[k].src = web_tag_at;
    int i = 0;
    while (val[i] && i < web_fval_len - 1) { web_fval[k][i] = val[i]; i++; }
    web_fval[k][i] = 0;
    if (width > 60) width = 60;
    if (type != f_hidden) web_put(' ');
    web_ctls[k].a = web_tlen;
    if (type != f_hidden) while (width-- > 0) web_raw('\2');
    web_ctls[k].b = web_tlen;
    if (type != f_hidden) web_raw(' ');
    return k;
}

// text between i and e with tags dropped and spaces squeezed (a button's or option's label)
static void web_inner_text(const char* s, int i, int e, char* out, int max) {
    int o = 0, tag = 0;
    for (; i < e && o < max - 1; i++) {
        if (s[i] == '<') tag = 1;
        else if (s[i] == '>') tag = 0;
        else if (!tag) {
            char c = s[i] == '\n' || s[i] == '\t' || s[i] == '\r' ? ' ' : s[i];
            if (c == ' ' && (!o || out[o - 1] == ' ')) continue;
            if ((uint8_t)c >= 32 && (uint8_t)c < 127) out[o++] = c;
        }
    }
    while (o && out[o - 1] == ' ') o--;
    out[o] = 0;
}

// form tags. returns where parsing continues (past a tag's content for textarea / button / select)
static int web_form_tag(const char* t, int close, const char* s, int n, int as, int an, int i) {
    const char* a = s + as;
    char name[64], val[web_fval_len], ty[16];
    if (!web_attr(a, an, "name", name, sizeof name)) name[0] = 0;
    if (!strcmp(t, "form")) {
        if (close) { web_form_cur = -1; return i; }
        if (web_nforms >= web_forms_max) return i;
        char act[256];
        if (!web_attr(a, an, "action", act, sizeof act)) act[0] = 0;
        if (!web_attr(a, an, "method", ty, sizeof ty)) ty[0] = 0;
        web_forms[web_nforms].action = web_hstr(act);
        web_forms[web_nforms].post = lc(ty[0]) == 'p';
        web_forms[web_nforms].src = web_tag_at;
        web_form_cur = web_nforms++;
        return i;
    }
    if (close) return i;
    if (!strcmp(t, "input")) {
        if (!web_attr(a, an, "type", ty, sizeof ty)) ty[0] = 0;
        for (int k = 0; ty[k]; k++) ty[k] = (char)lc(ty[k]);
        if (!web_attr(a, an, "value", val, sizeof val)) val[0] = 0;
        char num[8];
        int size = web_attr(a, an, "size", num, sizeof num) ? web_num(num) : 20;
        if (size < 4) size = 4;
        if (!strcmp(ty, "hidden")) web_ctl_add(f_hidden, name, val, 0);
        else if (!strcmp(ty, "checkbox") || !strcmp(ty, "radio")) {
            int k = web_ctl_add(ty[0] == 'c' ? f_check : f_radio, name, val[0] ? val : "on", 3);
            if (k >= 0) web_ctls[k].checked = web_flag(a, an, "checked");
        } else if (!strcmp(ty, "submit") || !strcmp(ty, "button") || !strcmp(ty, "reset")) {
            if (!val[0]) strcpy(val, ty[0] == 's' ? "submit" : ty[0] == 'r' ? "reset" : "button");
            web_ctl_add(ty[0] == 's' ? f_submit : f_button, ty[0] == 's' ? name : "", val, (int)strlen(val) + 2);
        } else if (!strcmp(ty, "image")) web_ctl_add(f_submit, "", "submit", 8);
        else if (!strcmp(ty, "file")) web_puts("[file upload not supported]");
        else web_ctl_add(!strcmp(ty, "password") ? f_pass : f_text, name, val, size);   // text, search, email, ...
        return i;
    }
    if (!strcmp(t, "textarea")) {
        int e = web_skip_to_end(s, n, i, "textarea"), k = 0;
        for (int m = i; m < e && s[m] != '<' && k < web_fval_len - 1; m++) val[k++] = s[m] == '\n' || s[m] == '\r' ? ' ' : s[m];
        val[k] = 0;
        char num[8];
        int cols = web_attr(a, an, "cols", num, sizeof num) ? web_num(num) : 40;
        web_ctl_add(f_area, name, val, cols < 10 ? 10 : cols);
        return e;
    }
    if (!strcmp(t, "button")) {
        int e = web_skip_to_end(s, n, i, "button");
        char label[64];
        web_inner_text(s, i, e - 9 > i ? e - 9 : i, label, sizeof label);
        if (!label[0]) strcpy(label, "submit");
        if (!web_attr(a, an, "type", ty, sizeof ty)) ty[0] = 0;
        if (!web_attr(a, an, "value", val, sizeof val)) val[0] = 0;
        int sub = !ty[0] || lc(ty[0]) == 's';
        int k = web_ctl_add(sub ? f_submit : f_button, sub ? name : "", val, (int)strlen(label) + 2);
        if (k >= 0) web_ctls[k].opt0 = web_hstr(label);   // the label (the value is what gets sent)
        return e;
    }
    if (!strcmp(t, "select")) {
        int e = web_skip_to_end(s, n, i, "select"), widest = 4;
        int k = web_ctl_add(f_select, name, "", 0);   // width set below, once the options are known
        if (k < 0) return e;
        web_tlen = web_ctls[k].a;                     // take back the space it put down
        web_ctls[k].opt0 = web_hlen;
        for (int m = i; m < e; m++) {
            if (s[m] != '<' || lc(s[m + 1]) != 'o' || lc(s[m + 2]) != 'p') continue;
            int oa = m + 7, oe = oa;
            while (oe < e && s[oe] != '>') oe++;
            int le = oe + 1;
            while (le < e && s[le] != '<') le++;
            char label[64], ov[web_fval_len];
            web_inner_text(s, oe + 1, le, label, sizeof label);
            if (!web_attr(s + oa, oe - oa, "value", ov, sizeof ov)) strcpy(ov, label);
            if (web_hstr(ov) < 0 || web_hstr(label) < 0) break;
            if (web_flag(s + oa, oe - oa, "selected")) web_ctls[k].sel = web_ctls[k].nopt;
            web_ctls[k].nopt++;
            if ((int)strlen(label) + 3 > widest) widest = (int)strlen(label) + 3;
            m = le - 1;
        }
        if (widest > 40) widest = 40;
        web_put(' ');
        web_ctls[k].a = web_tlen;
        while (widest--) web_raw('\2');
        web_ctls[k].b = web_tlen;
        web_raw(' ');
        return e;
    }
    return i;
}

// option j of a select: its value (what gets sent) or its label (what's shown)
static const char* web_opt(int k, int j, int label) {
    const char* p = web_hrefs + web_ctls[k].opt0;
    for (int x = 0; x < j * 2 + label; x++) p += strlen(p) + 1;
    return p;
}

// html -> web_text + web_links + web_title
static void web_html(const char* s, int n) {
    if (n > web_text_max) n = web_text_max;           // text never outgrows its source by much; keep it bounded
    static const char* const blank_tags[] = { "p", "h1", "h2", "h3", "h4", "h5", "h6", "ul", "ol", "table", "blockquote", "pre", "form", "dl", 0 };
    static const char* const line_tags[] = { "div", "tr", "dt", "dd", "section", "article", "header", "footer", "nav", "center",
                                             "main", "aside", "figure", "caption", "address", "li", "br", "hr", 0 };
    web_tlen = web_nlinks = web_hlen = web_nimgs = web_img_next = web_ncolr = web_nstk = 0;
    web_nctls = web_nforms = 0; web_form_cur = web_focus = -1;
    web_nscr = web_nspans = web_nostk = 0;
    web_cur_sty = 0; web_cur_rgb = 0;
    if (!web_again) web_pool_used = 0;                // a script's change keeps the images already loaded
    web_title[0] = 0;
    if (!web_again) web_css_reset();
    web_nanc = 0;
    web_css_load(s, n);
    int pre = 0, open_link = -1, plain = 1;
    for (int i = 0; i < n && i < 2048; i++) if (s[i] == '<') { plain = 0; break; }   // no tags at all: plain text
    for (int i = 0; i < n;) {
        char c = s[i];
        if (plain) { web_raw(c == '\t' ? ' ' : c); i++; continue; }
        if (c == '<') {
            web_tag_at = i;
            if (i + 3 < n && s[i + 1] == '!' && s[i + 2] == '-' && s[i + 3] == '-') {   // comment
                i += 4;
                while (i + 2 < n && !(s[i] == '-' && s[i + 1] == '-' && s[i + 2] == '>')) i++;
                i += 3;
                continue;
            }
            if (i + 1 < n && (s[i + 1] == '!' || s[i + 1] == '?')) {   // <!doctype ...>, <?xml ...?>
                while (i < n && s[i] != '>') i++;
                i++;
                continue;
            }
            int j = i + 1, close = 0;
            if (j < n && s[j] == '/') { close = 1; j++; }
            char t[16]; int tn = 0;
            while (j < n && tn < 15 && ((s[j] >= 'a' && s[j] <= 'z') || (s[j] >= 'A' && s[j] <= 'Z') || (s[j] >= '0' && s[j] <= '9'))) t[tn++] = (char)lc(s[j++]);
            t[tn] = 0;
            int as = j; char q = 0;
            while (j < n && (q || s[j] != '>')) { if (s[j] == '"' || s[j] == '\'') q = q == s[j] ? 0 : (q ? q : s[j]); j++; }
            int an = j - as;
            i = j + 1;
            if (!tn) { web_put('<'); i = as; continue; }  // a lone "<" in text
            if (!close && (!strcmp(t, "script") || !strcmp(t, "xcript"))) {   // xcript: a script that already ran
                int e = web_skip_to_end(s, n, i, "script"), b = e;
                while (b > i && s[b - 1] != '<') b--;
                char ty[40], src[256];
                if (!web_attr(s + as, an, "type", ty, sizeof ty)) ty[0] = 0;
                for (int k = 0; ty[k]; k++) ty[k] = (char)lc(ty[k]);
                int js = !ty[0] || web_has(ty, "javascript") || !strcmp(ty, "module") || !strcmp(ty, "text/jscript");
                if (t[0] == 's' && web_js_on && js && web_nscr < web_scr_max) {
                    int k = web_nscr++;
                    wj->scr[k].tag = web_tag_at; wj->scr[k].a = i; wj->scr[k].b = b > i ? b - 1 : i; wj->scr[k].end = e;
                    wj->scr[k].src = web_attr(s + as, an, "src", src, sizeof src) && src[0] ? web_hstr(src) : -1;
                }
                i = e;
                continue;
            }
            if (!close && (!strcmp(t, "style") || !strcmp(t, "xlimbo") || (web_js_on && !strcmp(t, "noscript")))) { i = web_skip_to_end(s, n, i, t); continue; }
            if (!close && web_hidden(t, s + as, an)) {   // display: none
                if (!web_is(t, web_void_tags)) i = web_match_close(s, n, i, t);
                continue;
            }
            if (!close && !strcmp(t, "title")) {
                int e = web_skip_to_end(s, n, i, "title"), k = 0;
                for (int m = i; m < e && s[m] != '<' && k < 31; m++) if (s[m] >= 32 && s[m] < 127) web_title[k++] = s[m];
                web_title[k] = 0;
                i = e;
                continue;
            }
            if (web_is(t, blank_tags)) web_nl(1);
            else if (web_is(t, line_tags)) web_nl(0);
            web_style_tag(t, close, s + as, an);
            web_anc_tag(t, close, s + as, an);
            if (!close && !strcmp(t, "link")) web_css_link(s + as, an);
            if (web_js_on) { if (close) web_el_close(t); else web_el_open(t, s + as, an); }
            if (web_is(t, (const char* const[]){ "form", "input", "textarea", "button", "select", 0 })) { i = web_form_tag(t, close, s, n, as, an, i); web_el_void(); continue; }
            if (!strcmp(t, "pre")) pre = !close;
            if (!close && !strcmp(t, "li")) web_puts("* ");
            if (!close && !strcmp(t, "hr")) { web_puts("--------------------------------"); web_nl(0); }
            if (!strcmp(t, "td") || !strcmp(t, "th")) web_put(' ');
            if (!close && !strcmp(t, "img")) {
                char alt[64], src[256], num[8];
                if (!web_attr(s + as, an, "alt", alt, sizeof alt)) alt[0] = 0;
                int sl = web_attr(s + as, an, "src", src, sizeof src) ? (int)strlen(src) : 0, al = (int)strlen(alt);
                if (sl && web_nimgs < web_imgs_max && web_hlen + sl + al + 2 < web_hrefs_cap) {
                    int k = web_nimgs++;
                    web_nl(0);
                    web_imgs[k].at = web_tlen; web_imgs[k].state = 0; web_imgs[k].px = 0;
                    web_imgs[k].w = web_attr(s + as, an, "width", num, sizeof num) ? web_num(num) : 0;
                    web_imgs[k].h = web_attr(s + as, an, "height", num, sizeof num) ? web_num(num) : 0;
                    web_imgs[k].src = web_hlen; strcpy(web_hrefs + web_hlen, src); web_hlen += sl + 1;
                    web_imgs[k].alt = web_hlen; strcpy(web_hrefs + web_hlen, alt); web_hlen += al + 1;
                    web_raw('\1'); web_raw('\n');
                } else if (alt[0]) { web_put('['); web_puts(alt); web_put(']'); }
            }
            web_el_void();
            if (!strcmp(t, "a")) {
                if (open_link >= 0) {                // close the previous link
                    web_links[open_link].b = web_tlen;
                    if (web_links[open_link].b > web_links[open_link].a) web_nlinks++;
                    open_link = -1;
                }
                char href[256];
                if (!close && web_nlinks < web_links_max && web_attr(s + as, an, "href", href, sizeof href) &&
                    web_hlen + (int)strlen(href) + 1 < web_hrefs_cap) {
                    open_link = web_nlinks;
                    web_links[open_link].a = web_tlen;
                    web_links[open_link].h = web_hlen;
                    strcpy(web_hrefs + web_hlen, href);
                    web_hlen += (int)strlen(href) + 1;
                }
            }
            continue;
        }
        if (c == '&') {
            int used, cp = web_entity(s + i, n - i, &used);
            if (cp >= 0) { web_uni((uint32_t)cp); i += used; continue; }
            web_put('&'); i++; continue;
        }
        if ((uint8_t)c >= 0x80) {                    // utf-8 sequence
            uint8_t b = (uint8_t)c;
            int len = b >= 0xF0 ? 4 : b >= 0xE0 ? 3 : b >= 0xC0 ? 2 : 1;
            uint32_t cp = len == 4 ? b & 7u : len == 3 ? b & 15u : len == 2 ? b & 31u : '?';
            for (int k = 1; k < len && i + k < n; k++) cp = (cp << 6) | ((uint8_t)s[i + k] & 63u);
            web_uni(cp);
            i += len;
            continue;
        }
        if (pre) { if (c == '\t') web_raw(' '); else if (c != '\r') web_raw(c); }
        else if (c == ' ' || c == '\n' || c == '\r' || c == '\t') web_put(' ');
        else if ((uint8_t)c >= 32) web_put(c);
        i++;
    }
    if (open_link >= 0) { web_links[open_link].b = web_tlen; if (web_links[open_link].b > web_links[open_link].a) web_nlinks++; }
    while (web_nostk) { int sp = wj->ostk[--web_nostk].span; if (sp >= 0) wj->spans[sp].b = web_tlen; }
    web_text[web_tlen] = 0;
    if (web_ncolr && web_colr[web_ncolr - 1].b == -1) web_colr[web_ncolr - 1].b = web_tlen;
    web_lines_cols = -1;
}

static void web_cat(char* d, const char* s) { int n = (int)strlen(d); while (*s && n < 255) d[n++] = *s++; d[n] = 0; }


// a link's href, relative to the page shown -> an address we can load ("" = can't)
static void web_resolve(const char* href, char* out) {
    out[0] = 0;
    int sec = !memcmp(web_cur, "https://", 8);        // the page's own scheme, for "//host/..." links
    if (!memcmp(href, "http://", 7) || !memcmp(href, "https://", 8)) web_cat(out, href);
    else if (href[0] == '/' && href[1] == '/') { strcpy(out, sec ? "https:" : "http:"); web_cat(out, href); }
    else if (href[0] == '#' || !href[0]) return;
    else {
        for (const char* c = href; *c && *c != '/' && *c != '?'; c++) if (*c == ':') return;   // mailto:, javascript: ...
        if (memcmp(web_cur, "http://", 7) && !sec) return;
        int origin = 7 + sec; while (web_cur[origin] && web_cur[origin] != '/') origin++;
        int keep;
        if (href[0] == '/') keep = origin;
        else if (href[0] == '?') { keep = origin; while (web_cur[keep] && web_cur[keep] != '?') keep++; }
        else { keep = origin; for (int i = origin; web_cur[i] && web_cur[i] != '?'; i++) if (web_cur[i] == '/') keep = i + 1; }
        memcpy(out, web_cur, (uint32_t)keep); out[keep] = 0;
        if (href[0] != '/' && href[0] != '?' && keep == origin) web_cat(out, "/");
        web_cat(out, href);
    }
    for (int i = 0; out[i]; i++) if (out[i] == '#') { out[i] = 0; break; }
    // duckduckgo's result links go through duckduckgo.com/l/?uddg=<the address>: go straight there
    const char* u = !memcmp(out, "https://duckduckgo.com/l/?", 26) ? out + 26 : 0;
    while (u && *u && memcmp(u, "uddg=", 5)) { while (*u && *u != '&') u++; if (*u) u++; }
    if (u && *u) {
        char t[256]; int n = 0;
        for (u += 5; *u && *u != '&' && n < 255; u++) {
            int h = u[0] == '%' && u[1] && u[2] ? (lc(u[1]) <= '9' ? u[1] - '0' : lc(u[1]) - 87) * 16 + (lc(u[2]) <= '9' ? u[2] - '0' : lc(u[2]) - 87) : -1;
            if (h >= 0) { t[n++] = (char)h; u += 2; } else t[n++] = *u == '+' ? ' ' : *u;
        }
        t[n] = 0;
        if (!memcmp(t, "http://", 7) || !memcmp(t, "https://", 8)) strcpy(out, t);
    }
}

// what was typed in the address bar -> an address: a url, a bare host name, or words to search for
static void web_from_input(const char* in, char* out) {
    int dot = 0, space = 0;
    for (const char* c = in; *c; c++) { if (*c == '.') dot = 1; if (*c == ' ') space = 1; }
    out[0] = 0;
    if (!memcmp(in, "https://", 8) || !memcmp(in, "http://", 7)) web_cat(out, in);
    else if (dot && !space) { strcpy(out, "http://"); web_cat(out, in); }
    else {
        strcpy(out, "https://html.duckduckgo.com/html/?q=");
        int n = (int)strlen(out);
        for (const char* c = in; *c && n < 250; c++) {
            if ((*c >= 'a' && *c <= 'z') || (*c >= 'A' && *c <= 'Z') || (*c >= '0' && *c <= '9')) out[n++] = *c;
            else if (*c == ' ') out[n++] = '+';
            else { out[n++] = '%'; out[n++] = "0123456789ABCDEF"[(uint8_t)*c >> 4]; out[n++] = "0123456789ABCDEF"[*c & 15]; }
        }
        out[n] = 0;
    }
}

static void web_set_addr(const char* s) { strcpy(web_addr, s); web_alen = (int)strlen(s); web_sel = 0; }

static void web_title_set(struct Win* w) {
    int n = 0; w->title[0] = '\0';
    sb_str(w->title, &n, web_title[0] ? web_title : "web browser");
    w->title[31] = '\0';
}

static const char web_start[] =
    "<title>kittix web</title><center><h1>kittix web</h1></center>"
    "<p>type an address or some words to search for in the bar above, then press enter.</p>"
    "<p>http:// and https:// sites open directly; https certificates are checked against mozilla's list "
    "of trusted authorities. searches go to duckduckgo (its version without javascript).</p>"
    "<ul><li><a href=\"https://html.duckduckgo.com/html/\">duckduckgo</a> - search the web"
    "<li><a href=\"http://68k.news/\">68k.news</a> - news headlines"
    "<li><a href=\"http://info.cern.ch/hypertext/WWW/TheProject.html\">info.cern.ch</a> - the first website"
    "<li><a href=\"http://example.com/\">example.com</a>"
    "<li><a href=\"http://neverssl.com/\">neverssl.com</a></ul>"
    "<p>keys: up / down / page up / page down / home / end scroll, esc undoes typing in the bar. "
    "click a blue link to follow it, click the scroll bar to page.</p>"
    "<p>buttons: &lt; back, &gt; forward, r reload, h this page, * bookmark. ctrl+f finds words in the page, ctrl+l goes to the bar, ctrl+r reloads, ctrl+d bookmarks.</p>";

static void web_show_start(void);
static void web_rerender(void);
static void web_title_set(struct Win* w);
static void web_init(struct Win* w) {
    if (!web_page) {                                  // first time: split the free ram between the buffers
        uint32_t b = ram_free_base, n = ram_free_size > 0x7FFF0000u ? 0x7FFF0000u : ram_free_size;
        if (n >= 192u << 20) {                        // room for scripts: their memory, the page's html, their tables
            web_jsmem_size = 48u << 20; web_jsmem = (uint8_t*)b; b += web_jsmem_size;
            web_doc_cap = 8 << 20;      web_doc = (char*)b;      b += (uint32_t)web_doc_cap;
            wj = (struct web_js_tables*)b;                      b += ((uint32_t)sizeof *wj + 15) & ~15u;
            n -= b - ram_free_base;
        }
        web_page_cap = (int)(n / 100 * 25);                         web_page = (char*)b;  b += (uint32_t)web_page_cap;
        web_text_max = (int)(n / 100 * 15);                         web_text = (char*)b;  b += (uint32_t)web_text_max;
        web_sty = (uint8_t*)b;                                                            b += (uint32_t)web_text_max;
        web_colr_max = (int)(n / 100 * 5 / sizeof(struct web_link)); web_colr = (struct web_link*)b; b += (uint32_t)web_colr_max * sizeof(struct web_link);
        web_lines_cap = (int)(n / 100 * 15 / sizeof(int));          web_lines = (int*)b;  b += (uint32_t)web_lines_cap * sizeof(int);
        web_links_max = (int)(n / 100 * 10 / sizeof(struct web_link)); web_links = (struct web_link*)b; b += (uint32_t)web_links_max * sizeof(struct web_link);
        web_hrefs_cap = (int)(n / 100 * 10);                        web_hrefs = (char*)b;  b += (uint32_t)web_hrefs_cap;
        web_pool_cap = n / 100 * 5;                // the shares add up to 100%                                web_pool = (uint8_t*)b;
    }
    if (!web_tlen && !web_cur[0]) web_show_start();
    web_title_set(w);
}

// bookmarks: ~/bookmarks.txt, a line each: the address, a space, the title
static const char web_bm_file[] = "~/bookmarks.txt";
static int web_bm_line(const char* t, const char* url) {   // where url's line starts in t, -1 = it has none
    int l = (int)strlen(url);
    for (int i = 0; t[i]; ) {
        if (!strncmp(t + i, url, (size_t)l) && (t[i + l] == ' ' || t[i + l] == '\n' || !t[i + l])) return i;
        while (t[i] && t[i] != '\n') i++;
        if (t[i]) i++;
    }
    return -1;
}
static int web_bm_has(void) { struct FSNode* f = web_cur[0] ? vfs_lookup(web_bm_file) : 0; return f && !f->is_dir && web_bm_line(f->data, web_cur) >= 0; }
static void web_bm_toggle(void) {
    if (memcmp(web_cur, "http", 4)) { strcpy(web_status, "only web pages can be bookmarked"); return; }
    struct FSNode* f = vfs_lookup(web_bm_file);
    if (!f) { vfs_touch(web_bm_file); f = vfs_lookup(web_bm_file); }
    if (!f || f->is_dir || !vfs_can_write(f)) { strcpy(web_status, "can't write ~/bookmarks.txt"); return; }
    int n = (int)strlen(f->data), at = web_bm_line(f->data, web_cur);
    char* t = (char*)kmalloc((size_t)n + 400);
    if (!t) { strcpy(web_status, "out of memory"); return; }
    memcpy(t, f->data, (uint32_t)n);
    if (at >= 0) {
        int e = at; while (e < n && t[e] != '\n') e++;
        if (e < n) e++;
        memmove(t + at, t + e, (uint32_t)(n - e)); n -= e - at;
    } else {
        if (n && t[n - 1] != '\n') t[n++] = '\n';
        for (const char* c = web_cur; *c; c++) t[n++] = *c;
        t[n++] = ' ';
        for (const char* c = web_title[0] ? web_title : web_cur; *c; c++) t[n++] = *c;
        t[n++] = '\n';
    }
    strcpy(web_status, !vfs_write(f, t, (uint32_t)n) ? "out of memory" : at >= 0 ? "bookmark removed" : "bookmarked: the h button shows your bookmarks");
    f->size = 0;
    kfree(t);
}

static void web_show_start(void) {
    web_js_on = 0;
    int n = (int)sizeof web_start - 1;
    memcpy(web_page, web_start, (uint32_t)n);
    struct FSNode* f = vfs_lookup(web_bm_file);
    if (f && !f->is_dir && f->data[0]) {
        #define PUT(str) do { const char* s_ = str; while (*s_) web_page[n++] = *s_++; } while (0)
        PUT("<h3>bookmarks</h3><ul>");
        for (const char* p = f->data; *p && n < 200000; ) {   // the address goes in twice when there is no title
            const char* e = p; while (*e && *e != ' ' && *e != '\n') e++;
            const char* a = p, *b = e, *end = e; while (*end && *end != '\n') end++;
            for (int part = 0; part < 2; part++) {
                PUT(part ? "\">" : "<li><a href=\"");
                if (part && *e == ' ' && end > e + 1) { a = e + 1; b = end; }
                for (const char* c = a; c < b && c - a < 300; c++) { if (*c == '<') PUT("&lt;"); else if (*c == '&') PUT("&amp;"); else if (*c == '"') PUT("&quot;"); else web_page[n++] = *c; }
            }
            PUT("</a>");
            p = *end ? end + 1 : end;
        }
        PUT("</ul>");
        #undef PUT
    }
    web_html(web_page, n);
    web_cur[0] = 0; web_set_addr(""); web_scroll = 0;
    strcpy(web_status, "ready");
}

static void web_push(char st[16][256], int* n, const char* u) {   // full: forgets the oldest
    if (*n == 16) { for (int i = 1; i < 16; i++) strcpy(st[i - 1], st[i]); (*n)--; }
    strcpy(st[(*n)++], u);
}
static void web_go(struct Win* w, const char* url, int push) {
    char* u = web_fetch_url;
    int n = 0;
    if (web_loading == 1) { strcpy(web_status, "still loading the last page..."); inv_win(w); return; }
    while (url[n] && n < 255) { u[n] = url[n]; n++; }
    u[n] = 0;
    if (!u[0]) return;
    if (!strcmp(u, "about:console") && wj) {
        if (push && web_cur[0]) { web_push(web_hist, &web_hn, web_cur); web_fn = 0; }
        web_show_console(); web_title_set(w); inv_all(); return;
    }
    if (push && web_cur[0]) {
        web_push(web_hist, &web_hn, web_cur);
    }
    if (push) web_fn = 0;
    web_find_len = 0;
    web_set_addr(u);
    n = 0; web_status[0] = '\0';
    sb_str(web_status, &n, "loading "); sb_str(web_status, &n, u);
    inv_win(w);
    web_img_next = web_nimgs; web_sheet_next = web_nsheets;   // stop loading this page's images and stylesheets
    if (web_loading) { strcpy(web_pending, u); return; }   // an image is mid-download: start when it's done
    web_loading = web_body_on ? net_fetch_post(u, web_body, web_page, web_page_cap) : net_fetch_start(u, web_page, web_page_cap);
    web_body_on = 0;
    web_last_got = 0; web_last_shown = pit_ticks;
}

// the bar's buttons: 0 back, 1 forward, 2 reload, 3 the start page, 4 bookmark this page or not
static void web_button(struct Win* w, int b) {
    inv_win(w);
    if (b == 4) { web_bm_toggle(); return; }
    if (web_loading == 1) { strcpy(web_status, "still loading the last page..."); return; }
    if (b == 0 && web_hn) { if (web_cur[0]) web_push(web_fwd, &web_fn, web_cur); web_go(w, web_hist[--web_hn], 0); }
    else if (b == 1 && web_fn) { if (web_cur[0]) web_push(web_hist, &web_hn, web_cur); web_go(w, web_fwd[--web_fn], 0); }
    else if (b == 2 && web_cur[0]) web_go(w, web_cur, 0);
    else if (b == 3) {
        if (web_cur[0]) { web_push(web_hist, &web_hn, web_cur); web_fn = 0; }
        web_pending[0] = 0; web_find_len = 0;
        web_show_start(); web_title_set(w); inv_all();
    }
}

// an image arrived in web_page: decode it into the pool
static void web_img_done(int k, int len) {
    uint32_t* out = (uint32_t*)(web_pool + ((web_pool_used + 3) & ~3u));
    uint32_t room = web_pool_cap - ((web_pool_used + 3) & ~3u);
    int w, h;
    web_imgs[k].state = 2;
    if (room > 0x7FFFFFFFu) room = 0x7FFFFFFFu;
    if (len > 0 && room > 4 && (!jpeg_decode((const uint8_t*)web_page, len, out, (int)(room / 4), &w, &h) ||
                                !png_decode((const uint8_t*)web_page, len, out, (int)room, &w, &h))) {
        web_imgs[k].px = out; web_imgs[k].w = w; web_imgs[k].h = h; web_imgs[k].state = 1;
        web_pool_used = ((web_pool_used + 3) & ~3u) + (uint32_t)(w * h * 4);
    }
    web_lines_cols = -1;                              // its height may have changed
}

// the fetch finished: show the page (or what went wrong)
static void web_done(struct Win* w, int len, const char* err) {
    const char* u = web_fetch_url;
    int n;
    strcpy(web_cur, u);
    web_set_addr(u);
    web_sel = 1;                                      // typing replaces the address: the bar is the only text field
    web_js_on = 0;                                    // the last page's scripts stop
    web_css_reset();
    if (len < 0) {
        static char msg[200];
        strcpy(msg, "<title>error</title><h2>could not load the page</h2><p>"); web_cat(msg, err); web_cat(msg, "</p>");
        web_html(msg, (int)strlen(msg));
        n = 0; web_status[0] = '\0'; sb_str(web_status, &n, "failed: "); sb_str(web_status, &n, err);
    } else {
        n = 0; web_status[0] = '\0';
        if (err[0]) { sb_str(web_status, &n, err); sb_str(web_status, &n, ", "); }
        sb_num(web_status, &n, (uint32_t)len); sb_str(web_status, &n, " bytes");
        if (len >= web_page_cap - 1) sb_str(web_status, &n, " (page cut short: out of memory)");
        web_scroll = 0;
        web_js_start(len);                            // renders it, then runs its scripts
    }
    web_scroll = 0;
    if (w) web_title_set(w);
    inv_all();                                        // the title shows in the taskbar too
}

// called every round of the desktop's main loop: keeps a background load going
static void web_poll(void) {
    int len; const char* err; uint32_t got;
    struct Win* w = (struct Win*)0;
    for (int i = 0; i < win_max; i++) if (wins[i].used && wins[i].type == win_web) w = &wins[i];
    if (web_js_on) web_js_timers();
    if (!web_loading) {
        if (web_pending[0]) {                         // a page was asked for while an image loaded
            strcpy(web_fetch_url, web_pending); web_pending[0] = 0;
            web_loading = web_body_on ? net_fetch_post(web_fetch_url, web_body, web_page, web_page_cap) : net_fetch_start(web_fetch_url, web_page, web_page_cap);
            web_body_on = 0;
            web_last_got = 0; web_last_shown = pit_ticks;
            return;
        }
        if (w && web_js_on && web_sheet_next < web_nsheets) {   // stylesheets first. js off: the page's html isn't kept, so it can't be drawn again
            strcpy(web_img_url, web_sheets[web_sheet_next++]);   // a copy: a redirect changes it
            if (net_fetch_start(web_img_url, web_page, web_page_cap)) web_loading = 4;
            return;
        }
        while (web_img_next < web_nimgs && web_imgs[web_img_next].state) web_img_next++;   // loaded before a script's change
        if (!w || web_img_next >= web_nimgs) return;
        web_resolve(web_hrefs + web_imgs[web_img_next].src, web_img_url);
        if (!web_img_url[0]) {                        // a kind of address we can't load
            web_imgs[web_img_next++].state = 2; web_lines_cols = -1; inv_win(w); return;
        }
        web_loading = net_fetch_start(web_img_url, web_page, web_page_cap) ? 2 : 0;
        return;
    }
    if (net_fetch_poll(&len, &err, &got)) {
        if (web_loading == 1 && w && got != web_last_got && pit_ticks - web_last_shown >= PIT_HZ / 4) {   // progress, 4 times a second
            int n = 0; web_status[0] = '\0';
            sb_str(web_status, &n, "loading: "); sb_num(web_status, &n, got / 1024); sb_str(web_status, &n, " kb");
            web_last_got = got; web_last_shown = pit_ticks;
            inv(cl_x(w), cl_y(w) + cl_h(w) - web_status_h, cl_w(w), web_status_h);
        }
        return;
    }
    int kind = web_loading;
    web_loading = 0;
    if (kind == 1) { web_done(w, len, err); return; }
    if (kind == 4) {
        if (!web_js_on || web_pending[0] || len <= 0 || err[0]) return;
        web_css_linked(web_page, len);
        web_rerender();
        if (w) inv_win(w);
        return;
    }
    if (kind == 3) {                                  // a page's <script src>
        if (!web_js_on) return;
        JsVal r;
        if (len <= 0) { char m[200]; int n = 0; m[0] = 0; sb_str(m, &n, "couldn't load script: "); sb_str(m, &n, err); web_log(m, n); }
        else if (js_eval(web_page, len, &r)) web_js_err();
        web_js_run();
        return;
    }
    if (web_img_next < web_nimgs) {                   // not cancelled by a new page
        web_img_done(web_img_next++, len);
        int n = 0; web_status[0] = '\0';
        sb_str(web_status, &n, "images: "); sb_num(web_status, &n, (uint32_t)web_img_next);
        sb_str(web_status, &n, " of "); sb_num(web_status, &n, (uint32_t)web_nimgs);
        if (w) inv_win(w);
    }
}

// ---- layout: the page is wrapped to the window width on every draw
static int web_cols(const struct Win* w) { int c = (cl_w(w) - 16 - web_sb_w) / 8; return c < 10 ? 10 : c; }
static int web_view_rows(const struct Win* w) { int r = (cl_h(w) - web_bar_h - web_status_h - 8) / 16; return r < 1 ? 1 : (r > 160 ? 160 : r); }

// one wrapped line starting at p: returns its length, *next = where the following line starts
static int web_line(int p, int cols, int* next) {
    if (p < web_tlen && (web_sty[p] & s_big)) cols /= 2;   // a big heading: double-size letters
    int e = p;
    while (e < web_tlen && web_text[e] != '\n' && e - p < cols) e++;
    if (e >= web_tlen || web_text[e] == '\n') { *next = e + 1; return e - p; }
    int b = e;
    while (b > p && web_text[b] != ' ') b--;           // too long: break at the last space
    if (b > p) { *next = b + 1; return b - p; }
    *next = e;
    return e - p;
}

// an image's size on screen: shrunk to fit the window. 0 = size not known yet (or failed)
static int web_img_size(int k, int cols, int* dw, int* dh) {
    int w = web_imgs[k].w, h = web_imgs[k].h;
    if (web_imgs[k].state == 2 || w <= 0 || h <= 0) return 0;
    if (w > cols * 8) { h = h * cols * 8 / w; w = cols * 8; }
    if (dw) *dw = w;
    *dh = h;
    return 1;
}

// the wrapped lines' start offsets, rebuilt only when the page or the window width changes
static void web_layout(const struct Win* w) {
    int cols = web_cols(w), next;
    if (cols == web_lines_cols) return;
    web_lines_cols = cols;
    web_nlines = 0;
    int im = 0;
    for (int p = 0; p < web_tlen && web_nlines < web_lines_cap; p = next) {
        web_line(p, cols, &next);
        int rows = (web_sty[p] & s_big) ? 2 : 1;
        if (web_text[p] == '\1') {                    // an image: as many rows as it is tall
            while (im < web_nimgs && web_imgs[im].at < p) im++;
            int dh;
            if (im < web_nimgs && web_img_size(im, cols, (int*)0, &dh)) rows = (dh + 15) / 16 + 1;
        }
        while (rows-- && web_nlines < web_lines_cap) web_lines[web_nlines++] = p;
    }
}

static int web_total(const struct Win* w) { web_layout(w); return web_nlines; }

static void web_clamp(const struct Win* w) {
    int max = web_total(w) - web_view_rows(w);
    if (web_scroll > max) web_scroll = max;
    if (web_scroll < 0) web_scroll = 0;
}

enum { web_ax = 146 };                                // where the address starts, after five buttons
static void web_btn(int x, int y, const char* label, uint32_t c) {
    gfx_fill(x, y, 24, 22, col_face);
    gfx_bevel(x, y, 24, 22, col_hi, col_dk);
    gfx_text(x + (24 - gfx_text_w(label)) / 2, y + 3, label, c, gfx_none);
}

static void web_draw_ctl(int c, int x, int y, int wpx) {
    int t = web_ctls[c].type;
    const char* v = web_fval[c];
    gfx_clip_push(x, y, wpx, 16);
    if (t == f_submit || t == f_button) {
        const char* label = web_ctls[c].opt0 >= 0 ? web_hrefs + web_ctls[c].opt0 : v;
        gfx_fill(x, y, wpx, 16, col_face);
        gfx_bevel(x, y, wpx, 16, col_hi, col_dk);
        gfx_text_mono(x + (wpx - (int)strlen(label) * 8) / 2, y, label, col_black, gfx_none);
    } else if (t == f_check || t == f_radio) {
        gfx_text_mono(x, y, t == f_check ? (web_ctls[c].checked ? "[x]" : "[ ]") : (web_ctls[c].checked ? "(*)" : "( )"), col_black, gfx_none);
    } else {
        gfx_fill(x, y, wpx, 16, col_white);
        gfx_frame(x, y, wpx, 16, web_focus == c ? col_sel : col_lo);
        if (t == f_select) {
            if (web_ctls[c].nopt) gfx_text_mono(x + 4, y, web_opt(c, web_ctls[c].sel, 1), col_black, gfx_none);
            gfx_fill(x + wpx - 14, y + 1, 13, 14, col_face);
            gfx_text(x + wpx - 12, y, "v", col_black, gfx_none);
        } else {
            char shown[web_fval_len];
            int n = (int)strlen(v), fit = (wpx - 10) / 8, from = n > fit ? n - fit : 0;
            for (int i = from; i <= n; i++) shown[i - from] = (t == f_pass && v[i]) ? '*' : v[i];
            gfx_text_mono(x + 3, y, shown, col_black, gfx_none);
            if (web_focus == c && ((pit_ticks / 50) & 1) == 0) gfx_fill(x + 3 + (n - from) * 8, y + 1, 2, 14, col_black);
        }
    }
    gfx_clip_pop();
}

static void draw_web(struct Win* w) {
    int ox = cl_x(w), oy = cl_y(w), cw = cl_w(w), ch = cl_h(w);
    // the bar: back, forward, reload, start page, bookmark, the address
    gfx_fill(ox, oy, cw, web_bar_h, col_face);
    int starred = web_bm_has();
    web_btn(ox + 4, oy + 4, "<", web_hn ? col_black : col_lo);
    web_btn(ox + 32, oy + 4, ">", web_fn ? col_black : col_lo);
    web_btn(ox + 60, oy + 4, "r", col_black);
    web_btn(ox + 88, oy + 4, "h", col_black);
    web_btn(ox + 116, oy + 4, "*", starred ? 0xE06000 : col_black);
    int ax = ox + web_ax, aw = cw - web_ax - 6;
    gfx_fill(ax, oy + 4, aw, 22, col_white);
    gfx_bevel(ax, oy + 4, aw, 22, col_lo, col_hi);
    int fit = (aw - 12) / 8, from = web_alen > fit ? web_alen - fit : 0;
    if (web_sel && web_alen) gfx_fill(ax + 4, oy + 7, (web_alen - from) * 8, 16, col_sel);
    gfx_text_mono(ax + 4, oy + 7, web_addr + from, web_sel ? col_white : col_black, gfx_none);
    if (web_focus == -1 && ((pit_ticks / 50) & 1) == 0) gfx_fill(ax + 4 + (web_alen - from) * 8, oy + 7, 2, 16, col_black);

    // the page
    int py = oy + web_bar_h, ph = ch - web_bar_h - web_status_h;
    gfx_fill(ox, py, cw, ph, col_white);
    web_clamp(w);
    int cols = web_cols(w), rows = web_view_rows(w), next;
    int p = web_scroll < web_nlines ? web_lines[web_scroll] : web_tlen;
    int li = 0, hi = web_nlinks;                      // first link that ends after p (links are in text order)
    while (li < hi) { int m = (li + hi) / 2; if (web_links[m].b <= p) li = m + 1; else hi = m; }
    int ci = 0; hi = web_ncolr;                       // first colour span that ends after p
    while (ci < hi) { int m = (ci + hi) / 2; if (web_colr[m].b <= p) ci = m + 1; else hi = m; }
    web_rows = 0;
    int im = 0;
    gfx_clip_push(ox, py, cw - web_sb_w, ph);
    for (int r = 0; r < rows && web_scroll + r < web_nlines; r++) {
        int line = web_scroll + r;
        p = web_lines[line];
        int len = web_line(p, cols, &next), first = line;
        while (first > 0 && web_lines[first - 1] == p) first--;
        int big = (web_sty[p] & s_big) ? 2 : 1, cw8 = 8 * big;
        int xoff = (web_sty[p] & s_center) ? (cols * 8 - len * cw8) / 2 : 0;
        if (xoff < 0) xoff = 0;
        web_row_off[r] = p; web_row_len[r] = len; web_row_x[r] = ox + 8 + xoff; web_row_cw[r] = cw8; web_rows = r + 1;
        if (web_text[p] == '\1') {                    // image rows: draw it once, at its first row
            while (im < web_nimgs && web_imgs[im].at < p) im++;
            if (im >= web_nimgs) continue;
            int dw = 0, dh, y = py + 4 + (r - (line - first)) * 16;
            if (r && line != first) continue;
            int ix = ox + 8;
            if ((web_sty[p] & s_center) && web_img_size(im, cols, &dw, &dh)) ix += (cols * 8 - dw) / 2;
            if (web_imgs[im].state == 1 && web_img_size(im, cols, &dw, &dh)) gfx_image(ix, y, dw, dh, web_imgs[im].px, web_imgs[im].w, web_imgs[im].h);
            else {                                    // not here (yet): a box with the alt text
                const char* alt = web_hrefs + web_imgs[im].alt;
                int bw = web_img_size(im, cols, &dw, &dh) ? dw : (int)strlen(alt) * 8 + 24;
                if (!web_img_size(im, cols, &dw, &dh)) dh = 16;
                gfx_frame(ox + 8, y, bw, dh, col_lo);
                gfx_text(ox + 12, y, alt[0] ? alt : (web_imgs[im].state ? "image" : "..."), col_text_dim, gfx_none);
                dw = bw;
            }
            for (int q = r; q < rows && web_scroll + q < web_nlines && web_lines[web_scroll + q] == p; q++) {
                web_row_off[q] = p; web_row_len[q] = dw / 8 + 1;   // clicks on the image hit its link
                web_row_x[q] = ix; web_row_cw[q] = 8;
            }
            continue;
        }
        if (line != first) {                          // second row of a big line: drawn with the first
            if (r) continue;
            web_row_x[r] = ox + 8 + xoff;
        }
        int gy = py + 4 + (r - (line - first)) * 16;
        while (ci < web_ncolr && web_colr[ci].b <= p) ci++;
        for (int k = 0; k < len; k++) {
            int o = p + k;
            if (web_text[o] == '\2') {                // a form control: draw this row's part of it
                int c = 0;
                while (c < web_nctls && web_ctls[c].b <= o) c++;
                if (c >= web_nctls) continue;
                int e = web_ctls[c].b < p + len ? web_ctls[c].b : p + len;
                web_draw_ctl(c, ox + 8 + xoff + k * cw8, gy, (e - o) * cw8);
                k += e - o - 1;
                continue;
            }
            while (li < web_nlinks && web_links[li].b <= o) li++;
            while (ci < web_ncolr && web_colr[ci].b <= o) ci++;
            int in_link = li < web_nlinks && web_links[li].a <= o;
            uint32_t fg = in_link ? col_link : (ci < web_ncolr && web_colr[ci].a <= o) ? (uint32_t)web_colr[ci].h : col_black;
            int gx = ox + 8 + xoff + k * cw8, st = web_sty[o];
            char ch2[2] = { web_text[o], 0 };
            if (o >= web_find_at && o < web_find_at + web_find_len) gfx_fill(gx, gy, cw8, 16 * big, 0xFFD34D);   // ctrl+f's match
            for (int b = 0; b <= ((st & s_bold) ? 1 : 0); b++) {   // bold: drawn twice, a pixel apart
                if (st & s_ital) {                    // italic: the top half leans right
                    gfx_clip_push(0, gy, gfx_w, 8 * big);
                    gfx_text_scaled(gx + b + big, gy, ch2, fg, big);
                    gfx_clip_pop();
                    gfx_clip_push(0, gy + 8 * big, gfx_w, 8 * big);
                    gfx_text_scaled(gx + b, gy, ch2, fg, big);
                    gfx_clip_pop();
                } else gfx_text_scaled(gx + b, gy, ch2, fg, big);
            }
            if (in_link) gfx_hline(gx, gy + 14 * big, cw8, col_link);
        }
    }
    gfx_clip_pop();
    // scroll bar: the thumb shows which part of the page is visible
    int sx = ox + cw - web_sb_w, total = web_total(w);
    gfx_fill(sx, py, web_sb_w, ph, col_face);
    gfx_vline(sx, py, ph, col_lo);
    if (total > rows) {
        int th = ph * rows / total, ty = py + (ph - (th < 12 ? 12 : th)) * web_scroll / (total - rows);
        if (th < 12) th = 12;
        gfx_fill(sx + 2, ty, web_sb_w - 3, th, col_face);
        gfx_bevel(sx + 2, ty, web_sb_w - 3, th, col_hi, col_dk);
    }
    // status line
    int sy = oy + ch - web_status_h;
    gfx_fill(ox, sy, cw, web_status_h, col_face);
    gfx_hline(ox, sy, cw, col_lo);
    gfx_clip_push(ox + 4, sy, cw - 8, web_status_h);
    if (web_finding) {
        char t[160]; int n = 0; t[0] = 0;
        sb_str(t, &n, "find: "); sb_str(t, &n, web_find); sb_str(t, &n, "_    ");
        sb_str(t, &n, web_find[0] && !web_find_len ? "not found" : "(enter: next, esc: done)");
        gfx_text(ox + 6, sy + 2, t, col_black, gfx_none);
    } else gfx_text(ox + 6, sy + 2, web_status, col_text_dim, gfx_none);
    gfx_clip_pop();
}

static void web_page_by(struct Win* w, int d) { web_scroll += d; web_clamp(w); inv_win(w); }

static void web_enc(char* q, int* n, int max, const char* s) {   // form url-encoding
    for (; *s && *n < max - 4; s++) {
        char c = *s;
        if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '-' || c == '_' || c == '.' || c == '~') q[(*n)++] = c;
        else if (c == ' ') q[(*n)++] = '+';
        else { q[(*n)++] = '%'; q[(*n)++] = "0123456789ABCDEF"[(uint8_t)c >> 4]; q[(*n)++] = "0123456789ABCDEF"[c & 15]; }
    }
    q[*n] = 0;
}

// sends form f; btn = the submit button pressed (-1: enter in a field)
static void web_submit(struct Win* w, int f, int btn) {
    if (f < 0) { strcpy(web_status, "this field isn't part of a form"); inv_win(w); return; }
    static char q[1024];
    int n = 0;
    q[0] = 0;
    for (int k = 0; k < web_nctls; k++) {
        int t = web_ctls[k].type;
        const char* name = web_hrefs + web_ctls[k].name, *v = web_fval[k];
        if (web_ctls[k].form != f || !name[0] || t == f_button) continue;
        if ((t == f_check || t == f_radio) && !web_ctls[k].checked) continue;
        if (t == f_submit && k != btn) continue;
        if (t == f_select) { if (!web_ctls[k].nopt) continue; v = web_opt(k, web_ctls[k].sel, 0); }
        if (n) q[n++] = '&';
        web_enc(q, &n, sizeof q, name);
        q[n++] = '=';
        web_enc(q, &n, sizeof q, v);
    }
    char to[256];
    const char* act = web_forms[f].action >= 0 ? web_hrefs + web_forms[f].action : "";
    if (act[0]) web_resolve(act, to); else strcpy(to, web_cur);
    if (!to[0]) { strcpy(web_status, "can't send this form (its address isn't http)"); inv_win(w); return; }
    if (web_forms[f].post) {
        strcpy(web_body, q); web_body_on = 1;
        web_go(w, to, 1);
        return;
    }
    int u = 0;
    while (to[u] && to[u] != '?') u++;
    if (u + 1 + n > 255) { strcpy(web_status, "form too big to send"); inv_win(w); return; }
    to[u++] = '?';
    strcpy(to + u, q);
    web_go(w, to, 1);
}

// ---------------------------------------------------------------- javascript
// pages run their scripts (src/js.c). the page's html stays in web_doc: scripts find, read and change
// elements there, and every change renders the page again from web_doc, keeping the scroll position,
// what was typed into forms and the images already loaded. an element a script holds on to is found
// again by its id: one without an id gets id="__jsN". elements made with createElement wait in an
// <xlimbo> at the end of web_doc, which is never shown. events reach handlers through a few lines of
// javascript (web_prelude), which also fills in what pages expect (navigator, Promise, localStorage).
// shortcut: no layout engine behind the dom: sizes and positions read as 0, css only changes colour,
//           display and bold / italic, there is no canvas, and scripts can't fetch (fetch rejects).
enum { el_doc = 1, el_el, el_style, el_cls, el_loc };
static int web_js_loaded, web_js_wpos = -1, web_js_ids, web_nel, web_render_gen;
static char web_js_nav[256];                          // an address a script asked for: opened when it returns
static JsVal web_docv, web_locv;
static int web_log_len, web_ls_len;

static struct Win* web_win(void) {
    for (int i = 0; i < win_max; i++) if (wins[i].used && wins[i].type == win_web) return &wins[i];
    return (struct Win*)0;
}

// ---- the console: what scripts log, and their errors (about:console shows it)
static void web_log(const char* s, int n) {
    if (!wj) return;
    if (n > web_log_cap / 2) n = web_log_cap / 2;
    if (web_log_len + n + 1 > web_log_cap) {          // full: drop the older half
        int keep = web_log_len / 2;
        memmove(wj->log, wj->log + web_log_len - keep, (uint32_t)keep);
        web_log_len = keep;
    }
    memcpy(wj->log + web_log_len, s, (uint32_t)n);
    web_log_len += n;
    wj->log[web_log_len++] = '\n';
}
void js_host_log(const char* s, int n) { web_log(s, n); }
static void web_js_err(void) {
    const char* m = js_errmsg();
    char b[200]; int n = 0; b[0] = 0;
    sb_str(b, &n, "error: "); sb_str(b, &n, m);
    web_log(b, n);
    n = 0; web_status[0] = 0;
    sb_str(web_status, &n, "script error: "); sb_str(web_status, &n, m);
    web_status[sizeof web_status - 1] = 0;
}

// milliseconds since 1970: the cmos clock once, then the timer
long long js_host_now_ms(void) {
    static long long base; static uint32_t base_ticks;
    if (!base) {
        for (int spin = 0; (cmos_read(0x0A) & 0x80) && spin < 20000; spin++) { }
        int bin = cmos_read(0x0B) & 4;
        int v[6] = { cmos_read(0x09), cmos_read(0x08), cmos_read(0x07), cmos_read(0x04) & 0x7F, cmos_read(0x02), cmos_read(0x00) };
        if (!bin) for (int i = 0; i < 6; i++) v[i] = bcd2bin(v[i]);
        int y = 2000 + v[0], m = v[1] < 1 || v[1] > 12 ? 1 : v[1];   // ints: no 64-bit division in the kernel
        y -= m <= 2;                                  // days from civil (h. hinnant), 1970-01-01 = 0
        int era = y / 400, yoe = y - era * 400, doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + v[2] - 1;
        int days = era * 146097 + yoe * 365 + yoe / 4 - yoe / 100 + doy - 719468;
        base = (((long long)days * 24 + v[3]) * 60 + v[4]) * 60000 + v[5] * 1000LL;
        base_ticks = pit_ticks;
    }
    return base + (long long)(pit_ticks - base_ticks) * (1000 / PIT_HZ);
}

// ---- web_doc: tags, attributes and elements
static int d_alnum(int c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '-' || c == '_'; }
static int doc_name(int p, char* t) {                 // the tag at p ('<'): its name, lowercase; returns where its attributes start
    int j = p + 1, k = 0;
    if (j < web_doc_len && web_doc[j] == '/') j++;
    while (j < web_doc_len && d_alnum(web_doc[j])) { if (k < 15) t[k++] = (char)lc(web_doc[j]); j++; }
    t[k] = 0;
    return j;
}
static int doc_tag_end(int p) {                       // just past the tag's '>'
    char q = 0; int j = p + 1;
    while (j < web_doc_len && (q || web_doc[j] != '>')) { if (web_doc[j] == '"' || web_doc[j] == '\'') q = q == web_doc[j] ? 0 : (q ? q : web_doc[j]); j++; }
    return j < web_doc_len ? j + 1 : web_doc_len;
}
// the attribute `name` of the tag at p: [*as, *ae) the whole attribute, [*vs, *ve) its value. 0 = none
static int doc_attr_at(int p, const char* name, int* as, int* ae, int* vs, int* ve) {
    char t[16];
    int i = doc_name(p, t), e = doc_tag_end(p) - 1, nl = (int)strlen(name);
    while (i < e) {
        while (i < e && (web_doc[i] == ' ' || web_doc[i] == '\t' || web_doc[i] == '\n' || web_doc[i] == '\r' || web_doc[i] == '/')) i++;
        int s0 = i;
        while (i < e && web_doc[i] != '=' && web_doc[i] != ' ' && web_doc[i] != '>' && web_doc[i] != '\t' && web_doc[i] != '\n' && web_doc[i] != '/') i++;
        int ne = i, v0 = i, v1 = i;
        while (i < e && (web_doc[i] == ' ' || web_doc[i] == '\n')) i++;
        if (i < e && web_doc[i] == '=') {
            i++;
            while (i < e && (web_doc[i] == ' ' || web_doc[i] == '\n')) i++;
            char q = web_doc[i] == '"' || web_doc[i] == '\'' ? web_doc[i++] : 0;
            v0 = i;
            while (i < e && (q ? web_doc[i] != q : (web_doc[i] != ' ' && web_doc[i] != '\t' && web_doc[i] != '\n'))) i++;
            v1 = i;
            if (q && i < e) i++;
        } else i = ne;
        if (ne == s0) { i++; continue; }
        int k = 0;
        while (k < nl && s0 + k < ne && lc(web_doc[s0 + k]) == name[k]) k++;
        if (k == nl && ne - s0 == nl) { *as = s0; *ae = i; *vs = v0; *ve = v1; return 1; }
    }
    return 0;
}
// the attribute's value, its &entities decoded (utf-8 kept). 0 = no such attribute
static int doc_attr(int p, const char* name, char* out, int max) {
    int as, ae, vs, ve, o = 0;
    if (!doc_attr_at(p, name, &as, &ae, &vs, &ve)) return 0;
    for (int j = vs; j < ve && o < max - 4; ) {
        int used, cp = web_doc[j] == '&' ? web_entity(web_doc + j, ve - j, &used) : -1;
        if (cp >= 0) {
            if (cp < 0x80) out[o++] = (char)cp;
            else if (cp < 0x800) { out[o++] = (char)(0xC0 | cp >> 6); out[o++] = (char)(0x80 | (cp & 63)); }
            else { out[o++] = (char)(0xE0 | cp >> 12); out[o++] = (char)(0x80 | ((cp >> 6) & 63)); out[o++] = (char)(0x80 | (cp & 63)); }
            j += used;
        } else out[o++] = web_doc[j++];
    }
    out[o] = 0;
    return 1;
}
// replaces [a, b) of web_doc with s (s may be 0: just makes room). 0 = no room
static int doc_splice(int a, int b, const char* s, int n) {
    if (web_doc_len - (b - a) + n > web_doc_cap - 1) { js_throw("the page grew too big"); return 0; }
    memmove(web_doc + a + n, web_doc + b, (uint32_t)(web_doc_len - b));
    if (s) memcpy(web_doc + a, s, (uint32_t)n);
    web_doc_len += n - (b - a);
    web_doc[web_doc_len] = 0;
    web_js_dirty = 1;
    if (web_js_wpos >= b) web_js_wpos += n - (b - a);   // document.write's place moves with the text before it
    else if (web_js_wpos > a) web_js_wpos = a + n;
    return 1;
}
static void doc_set_attr(int p, const char* name, const char* v) {   // v = 0: removes the attribute
    int as, ae, vs, ve;
    char* b = wj->scratch;
    int n = 0, cap = (int)sizeof wj->scratch - 8;
    if (v) {
        char q = '"';
        for (const char* c = v; *c; c++) if (*c == '"') q = '\'';
        b[n++] = ' ';
        for (const char* c = name; *c && n < 64; c++) b[n++] = *c;
        b[n++] = '='; b[n++] = q;
        for (const char* c = v; *c && n < cap; c++) b[n++] = *c == q ? '`' : *c;   // shortcut: a value with both quote kinds loses one
        b[n++] = q;
    }
    if (doc_attr_at(p, name, &as, &ae, &vs, &ve)) { doc_splice(as - 1, ae, b, n); return; }
    if (!v) return;
    int e = doc_tag_end(p) - 1;
    if (e > p && web_doc[e - 1] == '/') e--;
    doc_splice(e, e, b, n);
}

static int doc_next(int i) {                          // the next tag (start or end) at or after i: its '<', or -1
    for (; i + 2 < web_doc_len; i++) {
        if (web_doc[i] != '<') continue;
        char c = web_doc[i + 1];
        if (c == '!' && web_doc[i + 2] == '-') {      // a comment
            i += 3;
            while (i + 2 < web_doc_len && !(web_doc[i] == '-' && web_doc[i + 1] == '-' && web_doc[i + 2] == '>')) i++;
            continue;
        }
        if ((lc(c) >= 'a' && lc(c) <= 'z') || (c == '/' && lc(web_doc[i + 2]) >= 'a' && lc(web_doc[i + 2]) <= 'z')) return i;
    }
    return -1;
}
static int doc_raw(const char* t) { return web_is(t, (const char* const[]){ "script", "xcript", "style", "textarea", "title", "noscript", 0 }); }
// where scanning goes on after the start tag at p: past the text of a script, style, ... (and xlimbo, if asked)
static int doc_skip(int p, const char* t, int skip_limbo) {
    int e = doc_tag_end(p);
    if (doc_raw(t) || (skip_limbo && !strcmp(t, "xlimbo"))) return web_skip_to_end(web_doc, web_doc_len, e, t[0] == 'x' && t[1] == 'c' ? "script" : t);
    return e;
}
static int doc_implicit(const char* t) { return web_is(t, (const char* const[]){ "p", "li", "td", "th", "tr", "option", "dt", "dd", 0 }); }
static int doc_limbo(void) {                          // where the limbo starts (or the end)
    for (int i = web_doc_len - 8; i >= 0; i--) if (web_doc[i] == '<' && !memcmp(web_doc + i + 1, "xlimbo", 6)) return i;
    return web_doc_len;
}
// the end of the content of the element at p: its "</name" (or the sibling that ends an unclosed <li>).
// -1: a void element, or one never closed
static int doc_close(int p) {
    char t[16], u[16];
    doc_name(p, t);
    if (web_is(t, web_void_tags)) return -1;
    int i = doc_tag_end(p), depth = 1, imp = doc_implicit(t);
    if (doc_raw(t) || !strcmp(t, "xlimbo")) {
        int e = web_skip_to_end(web_doc, web_doc_len, i, t[0] == 'x' && t[1] == 'c' ? "script" : t);
        if (e >= web_doc_len && (e <= 0 || web_doc[e - 1] != '>')) return -1;
        while (e > i && web_doc[e - 1] != '<') e--;
        return e - 1;
    }
    while ((i = doc_next(i)) >= 0) {
        int close = web_doc[i + 1] == '/';
        doc_name(i, u);
        if (!strcmp(u, t)) {
            if (close) { if (--depth == 0) return i; }
            else if (imp && depth == 1) return i;     // <li>a<li>b: the second ends the first
            else depth++;
        } else if (close && imp && depth == 1 && !web_is(u, (const char* const[]){ "b", "i", "a", "span", "em", "strong", "font", "u", 0 })) return i;   // </ul> ends an open <li>
        i = close ? doc_tag_end(i) : doc_skip(i, u, 0);
    }
    if (!strcmp(t, "body") || !strcmp(t, "html")) return doc_limbo();
    return -1;
}
static int doc_content(int p, int* a) { int c = doc_close(p); *a = doc_tag_end(p); return c < 0 ? *a : c; }   // [*a, return)
static int doc_outer(int p) {                         // just past the element at p
    int c = doc_close(p);
    if (c < 0) return doc_tag_end(p);
    if (web_doc[c + 1] != '/') return c;              // ended by a sibling (or the limbo, for an unclosed <body>)
    return doc_tag_end(c);
}

// all elements around position p, outermost first: their '<'. returns how many
static int doc_ancestors(int p, int* out, int max) {
    int n = 0;
    char t[16], u[16];
    for (int i = doc_next(0); i >= 0 && i < p; ) {
        int close = web_doc[i + 1] == '/';
        doc_name(i, t);
        if (close) {
            for (int k = n - 1; k >= 0; k--) { doc_name(out[k], u); if (!strcmp(u, t)) { n = k; break; } }
            i = doc_next(doc_tag_end(i));
            continue;
        }
        int e = doc_skip(i, t, 0);
        if (e > p) { if (n < max) out[n++] = i; break; }   // inside this one's raw text
        if (!web_is(t, web_void_tags)) {
            if (doc_implicit(t) && n) { doc_name(out[n - 1], u); if (!strcmp(u, t)) n--; }
            if (n < max) out[n++] = i;
        }
        i = doc_next(e);
    }
    if (p >= 0 && web_doc[p] == '<' && web_doc[p + 1] != '/') {   // p itself closes an open sibling: <li>a<li>p
        doc_name(p, t);
        if (doc_implicit(t) && n) { doc_name(out[n - 1], u); if (!strcmp(u, t)) n--; }
    }
    return n;
}

static int doc_find_id(const char* id, int skip_limbo) {   // the element with this id: its '<', or -1
    char t[16], v[64];
    for (int i = doc_next(0); i >= 0; ) {
        if (web_doc[i + 1] == '/') { i = doc_next(doc_tag_end(i)); continue; }
        doc_name(i, t);
        if (doc_attr(i, "id", v, sizeof v) && !strcmp(v, id)) return i;
        i = doc_next(doc_skip(i, t, skip_limbo));
    }
    return -1;
}
static int doc_find_tag(const char* name) {
    char t[16];
    for (int i = doc_next(0); i >= 0; i = doc_next(i + 1)) if (web_doc[i + 1] != '/') { doc_name(i, t); if (!strcmp(t, name)) return i; }
    return -1;
}

// ---- element handles
static JsVal el_val(int p) {                          // the handle of the element at p (it gets an id if it has none)
    char id[48];
    if (p < 0) return js_null();
    if (!doc_attr(p, "id", id, sizeof id) || !id[0]) {
        int n = 0; id[0] = 0;
        sb_str(id, &n, "__js"); sb_num(id, &n, (uint32_t)web_js_ids++);
        doc_set_attr(p, "id", id);
    }
    for (int k = 0; k < web_nel; k++) if (!strcmp(wj->el_id[k], id)) return wj->el_obj[k];
    if (web_nel >= web_el_max) { js_throw("too many elements"); return js_null(); }
    strcpy(wj->el_id[web_nel], id);
    wj->el_obj[web_nel] = js_host(el_el, web_nel);
    return wj->el_obj[web_nel++];
}
static int el_pos(JsVal v) {                          // a handle's element in web_doc: its '<' (-1: none)
    int h = js_host_id(v, el_el);
    if (h < 0) h = js_host_id(v, el_style);
    if (h < 0) h = js_host_id(v, el_cls);
    return h < 0 ? -1 : doc_find_id(wj->el_id[h], 0);
}
static int doc_body(void) {                           // <body>, made if the page has none
    int p = doc_find_tag("body");
    if (p >= 0) return p;
    int at = 0;
    for (int i = doc_next(0); i >= 0; i = doc_next(i + 1)) {
        char t[16]; doc_name(i, t);
        if (!strcmp(t, "head") && web_doc[i + 1] == '/') { at = doc_tag_end(i); break; }
    }
    doc_splice(at, at, "<body>", 6);
    return at;
}
static void doc_ensure_limbo(void) {
    if (doc_limbo() >= web_doc_len) doc_splice(web_doc_len, web_doc_len, "<xlimbo></xlimbo>", 17);
}

// element text: tags dropped, entities decoded, scripts left out. into scratch (cut to fit)
static JsVal doc_text(int a, int b) {
    char* o = wj->scratch;
    int n = 0, cap = (int)sizeof wj->scratch - 4;
    char t[16];
    for (int i = a; i < b && n < cap; ) {
        char c = web_doc[i];
        if (c == '<') {
            int e = doc_tag_end(i);
            if (web_doc[i + 1] != '/') { doc_name(i, t); if (!strcmp(t, "script") || !strcmp(t, "xcript") || !strcmp(t, "style")) e = doc_skip(i, t, 0); }
            i = e;
            continue;
        }
        if (c == '&') { int used, cp = web_entity(web_doc + i, b - i, &used); if (cp >= 0) { if (cp == 0xA0) cp = ' '; if (cp < 0x80) o[n++] = (char)cp; else if (cp < 0x800) { o[n++] = (char)(0xC0 | cp >> 6); o[n++] = (char)(0x80 | (cp & 63)); } else { o[n++] = (char)(0xE0 | cp >> 12); o[n++] = (char)(0x80 | ((cp >> 6) & 63)); o[n++] = (char)(0x80 | (cp & 63)); } i += used; continue; } }
        o[n++] = c; i++;
    }
    return js_str(o, n);
}
static int doc_put_text(int a, int b, const char* s, int n) {   // replaces [a, b) with s as text (escaped)
    int m = 0;
    for (int i = 0; i < n; i++) m += s[i] == '<' || s[i] == '>' ? 4 : s[i] == '&' ? 5 : 1;
    if (!doc_splice(a, b, 0, m)) return 0;
    char* o = web_doc + a;
    for (int i = 0; i < n; i++) {
        if (s[i] == '<') { memcpy(o, "&lt;", 4); o += 4; }
        else if (s[i] == '>') { memcpy(o, "&gt;", 4); o += 4; }
        else if (s[i] == '&') { memcpy(o, "&amp;", 5); o += 5; }
        else *o++ = s[i];
    }
    return 1;
}
static JsVal doc_slice(int a, int b) { return js_str(web_doc + a, b - a); }

// moves the element at p to `to` (p's own text is taken out first). returns where it went
static int doc_move(int p, int to) {
    int e = doc_outer(p), n = e - p;
    if (to > p && to < e) return p;                   // into itself
    JsVal copy = js_str(web_doc + p, n);              // the text, kept in script memory while it moves
    int len; const char* c = js_chars(copy, &len);
    doc_splice(p, e, 0, 0);
    if (to >= e) to -= n;
    doc_splice(to, to, c, len);
    return to;
}
static int doc_limbo_end(void) { doc_ensure_limbo(); int l = doc_limbo(); return doc_close(l) < 0 ? web_doc_len : doc_close(l); }

// ---- selectors: tag, #id, .class, [attr], [attr=value], combined, with spaces between (descendants) and
// commas. shortcut: '>' counts as a space and :pseudo-classes are ignored
static int sel_one(int p, const char* s, int n) {
    char t[16], v[256], w[64];
    doc_name(p, t);
    int i = 0;
    if (i < n && (d_alnum(s[i]) || s[i] == '*')) {
        int k = 0;
        while (i < n && (d_alnum(s[i]) || s[i] == '*')) { if (k < 15) w[k++] = (char)lc(s[i]); i++; }
        w[k] = 0;
        if (strcmp(w, "*") && strcmp(w, t)) return 0;
    }
    while (i < n) {
        char k = s[i++];
        int j = i, wl = 0;
        if (k == '[') {
            char an[32], av[64]; int al = 0, hv = 0; av[0] = 0;
            while (i < n && s[i] != '=' && s[i] != ']' && s[i] != '~' && s[i] != '^' && s[i] != '$' && s[i] != '*') { if (al < 31) an[al++] = (char)lc(s[i]); i++; }
            an[al] = 0;
            char op = i < n && s[i] != '=' && s[i] != ']' ? s[i++] : '=';
            if (i < n && s[i] == '=') {
                i++; hv = 1;
                char q = i < n && (s[i] == '"' || s[i] == '\'') ? s[i++] : 0;
                int vl = 0;
                while (i < n && (q ? s[i] != q : s[i] != ']')) { if (vl < 63) av[vl++] = s[i]; i++; }
                av[vl] = 0;
                if (q) i++;
            }
            while (i < n && s[i] != ']') i++;
            i++;
            if (!doc_attr(p, an, v, sizeof v)) return 0;
            if (hv) {
                int vl = (int)strlen(v), avl = (int)strlen(av);
                if (op == '=' && strcmp(v, av)) return 0;
                if (op == '^' && memcmp(v, av, (uint32_t)avl)) return 0;
                if (op == '$' && (vl < avl || strcmp(v + vl - avl, av))) return 0;
                if ((op == '*' || op == '~') && !web_has(v, av)) return 0;
            }
            continue;
        }
        while (i < n && d_alnum(s[i])) { if (wl < 63) w[wl++] = s[i]; i++; }
        w[wl] = 0;
        if (k == '#') { if (!doc_attr(p, "id", v, sizeof v) || strcmp(v, w)) return 0; }
        else if (k == '.') {
            if (!doc_attr(p, "class", v, sizeof v)) return 0;
            int ok = 0;
            for (char* c = v; *c && !ok; ) {
                while (*c == ' ') c++;
                int l = 0; while (c[l] && c[l] != ' ') l++;
                ok = l == wl && !memcmp(c, w, (uint32_t)l);
                c += l;
            }
            if (!ok) return 0;
        } else if (k == ':') {                        // a pseudo-class: skip it and any (...)
            if (i < n && s[i] == '(') { int d = 0; while (i < n) { if (s[i] == '(') d++; if (s[i] == ')' && !--d) { i++; break; } i++; } }
            (void)j;
        } else return 0;
    }
    return 1;
}
static int sel_match(int p, const int* anc, int na, const char* s, int n) {   // one selector (no commas)
    int ps[16], pl[16], np = 0;
    for (int i = 0; i < n; ) {
        while (i < n && (s[i] == ' ' || s[i] == '>' || s[i] == '+' || s[i] == '~')) i++;
        if (i >= n) break;
        int st = i, br = 0;
        while (i < n && (br || (s[i] != ' ' && s[i] != '>' && s[i] != '+' && s[i] != '~'))) { if (s[i] == '[') br = 1; if (s[i] == ']') br = 0; i++; }
        if (np < 16) { ps[np] = st; pl[np++] = i - st; }
    }
    if (!np || !sel_one(p, s + ps[np - 1], pl[np - 1])) return 0;
    int k = np - 2;
    for (int j = na - 1; j >= 0 && k >= 0; j--) if (sel_one(anc[j], s + ps[k], pl[k])) k--;
    return k < 0;
}
static int sel_any(int p, const int* anc, int na, const char* s) {   // comma-separated selectors
    for (int i = 0; s[i]; ) {
        int st = i, br = 0;
        while (s[i] && (br || s[i] != ',')) { if (s[i] == '[') br = 1; if (s[i] == ']') br = 0; i++; }
        if (sel_match(p, anc, na, s + st, i - st)) return 1;
        if (s[i]) i++;
    }
    return 0;
}
static JsVal web_hv[1024];                            // handles being made for a list of elements
// elements in [from, to) matching sel: handles in an array (first only: the handle, or null)
static JsVal doc_query(const char* sel, int from, int to, int first) {
    static int found[1024];
    int nf = 0, anc[96], na = 0;
    char t[16], u[16];
    for (int i = doc_next(from); i >= 0 && i < to && nf < 1024; ) {
        int close = web_doc[i + 1] == '/';
        doc_name(i, t);
        if (close) {
            for (int k = na - 1; k >= 0; k--) { doc_name(anc[k], u); if (!strcmp(u, t)) { na = k; break; } }
            i = doc_next(doc_tag_end(i));
            continue;
        }
        if (doc_implicit(t) && na) { doc_name(anc[na - 1], u); if (!strcmp(u, t)) na--; }
        if (sel_any(i, anc, na, sel)) { found[nf++] = i; if (first) break; }
        if (!web_is(t, web_void_tags) && !doc_raw(t) && na < 96) anc[na++] = i;
        i = doc_next(doc_skip(i, t, 1));
    }
    if (first) return nf ? el_val(found[0]) : js_null();
    for (int k = nf - 1; k >= 0; k--) web_hv[k] = el_val(found[k]);   // last first: a new id only moves what comes after it
    JsVal* hv = web_hv;
    JsVal arr = js_arr();
    for (int k = 0; k < nf; k++) js_push(arr, hv[k]);
    return arr;
}
static JsVal el_children(int p, int which) {          // 0 all (an array), 1 first, 2 last
    int a, c = doc_content(p, &a), last = -1, firstp = -1;
    JsVal arr = js_arr();
    static int kids[1024];
    int nk = 0;
    char t[16];
    for (int i = doc_next(a); i >= 0 && i < c; ) {
        if (web_doc[i + 1] == '/') { i = doc_next(doc_tag_end(i)); continue; }
        doc_name(i, t);
        if (!strcmp(t, "xlimbo")) break;
        if (firstp < 0) firstp = i;
        last = i;
        if (nk < 1024) kids[nk++] = i;
        int e = doc_outer(i);
        i = doc_next(e > i ? e : i + 1);
    }
    if (which == 1) return el_val(firstp);
    if (which == 2) return el_val(last);
    for (int k = nk - 1; k >= 0; k--) web_hv[k] = el_val(kids[k]);
    for (int k = 0; k < nk; k++) js_push(arr, web_hv[k]);
    return arr;
}
static int el_parent(int p) { static int anc[96]; int n = doc_ancestors(p, anc, 96); return n ? anc[n - 1] : -1; }
static JsVal el_sibling(int p, int dir) {
    int par = el_parent(p);
    if (par < 0) return js_null();
    JsVal kids = el_children(par, 0), me = el_val(p);
    for (int i = 0; ; i++) {
        char k[12]; int n = 0; k[0] = 0; sb_num(k, &n, (uint32_t)i);
        JsVal c = js_get(kids, k);
        if (!js_is_obj(c)) return js_null();
        if (js_same(c, me)) { n = 0; k[0] = 0; if (i + dir < 0) return js_null(); sb_num(k, &n, (uint32_t)(i + dir)); c = js_get(kids, k); return js_is_obj(c) ? c : js_null(); }
    }
}

// ---- form controls behind elements
static int web_ctl_of(int p) { for (int k = 0; k < web_nctls; k++) if (web_ctls[k].src == p) return k; return -1; }

// ---- timers
static int web_timer_id;
static JsVal w_timer(JsVal* a, int n, int every) {
    int ms = n > 1 ? (int)js_toint(a[1]) : 0, slot = -1;
    for (int i = 0; i < web_timers_max && slot < 0; i++) if (!wj->timers[i].id) slot = i;
    if (slot < 0) { js_throw("too many timers"); return js_undef(); }
    uint32_t t = (uint32_t)(ms < 0 ? 0 : ms) * PIT_HZ / 1000;
    if (!t) t = 1;
    wj->timers[slot].id = ++web_timer_id; wj->timers[slot].due = pit_ticks + t; wj->timers[slot].every = every ? t : 0;
    wj->timers[slot].fn = n ? a[0] : js_undef(); wj->timers[slot].arg = n > 2 ? a[2] : js_undef();
    return js_int(web_timer_id);
}
static JsVal w_settimeout(JsVal th, JsVal* a, int n) { (void)th; return w_timer(a, n, 0); }
static JsVal w_setinterval(JsVal th, JsVal* a, int n) { (void)th; return w_timer(a, n, 1); }
static JsVal w_cleartimer(JsVal th, JsVal* a, int n) {
    (void)th;
    int id = n ? (int)js_toint(a[0]) : 0;
    for (int i = 0; i < web_timers_max; i++) if (id && wj->timers[i].id == id) wj->timers[i].id = 0;
    return js_undef();
}
static JsVal w_raf(JsVal th, JsVal* a, int n) { (void)th; JsVal b[3] = { n ? a[0] : js_undef(), js_int(16), js_int((long long)(pit_ticks * (1000 / PIT_HZ))) }; return w_timer(b, 3, 0); }
static void web_js_timers(void) {
    int ran = 0;
    if (!js_alive()) { web_js_on = 0; return; }
    for (int i = 0; i < web_timers_max && web_js_on; i++) {
        if (!wj->timers[i].id || (int32_t)(pit_ticks - wj->timers[i].due) < 0) continue;
        JsVal f = wj->timers[i].fn, arg = wj->timers[i].arg;
        if (wj->timers[i].every) wj->timers[i].due = pit_ticks + wj->timers[i].every;
        else wj->timers[i].id = 0;
        int err = 0;
        if (js_is_fn(f)) js_call_fn(f, js_undef(), &arg, 1, &err);
        else { int l; const char* c = js_chars(f, &l); JsVal r; err = js_eval(c, l, &r); }
        if (err) web_js_err();
        ran = 1;
    }
    if (ran) web_js_after();
}

// ---- window
static JsVal w_alert(JsVal th, JsVal* a, int n) {
    (void)th;
    char m[64];
    js_cstr(n ? a[0] : js_str("", 0), m, sizeof m);
    notify(m);
    int l; const char* c = js_chars(n ? a[0] : js_str("", 0), &l);
    web_log(c, l);
    return js_undef();
}
static JsVal w_confirm(JsVal th, JsVal* a, int n) { w_alert(th, a, n); return js_bool(1); }   // shortcut: confirm says yes, prompt gives its default
static JsVal w_prompt(JsVal th, JsVal* a, int n) { w_alert(th, a, n); return n > 1 ? a[1] : js_str("", 0); }
static JsVal w_back(JsVal th, JsVal* a, int n) { (void)th; (void)a; (void)n; if (web_hn) strcpy(web_js_nav, web_hist[web_hn - 1]); return js_undef(); }
static JsVal w_scrollto(JsVal th, JsVal* a, int n) { (void)th; web_scroll = n > 1 ? (int)js_toint(a[1]) / 16 : 0; return js_undef(); }
static JsVal w_scrollby(JsVal th, JsVal* a, int n) { (void)th; web_scroll += n > 1 ? (int)js_toint(a[1]) / 16 : 0; return js_undef(); }
static JsVal w_open(JsVal th, JsVal* a, int n) {
    (void)th;
    char h[256];
    if (n) { js_cstr(a[0], h, sizeof h); web_resolve(h, web_js_nav); }
    return js_null();
}
// localStorage: shared by every site and lost at reboot (shortcut: no disk; per-site storage when it has one)
static int ls_find(const char* k) {
    for (int i = 0; i < web_ls_len; ) {
        int kl = (int)strlen(wj->ls + i), vl = (int)strlen(wj->ls + i + kl + 1);
        if (!strcmp(wj->ls + i, k)) return i;
        i += kl + vl + 2;
    }
    return -1;
}
static void ls_del(const char* k) {
    int i = ls_find(k);
    if (i < 0) return;
    int kl = (int)strlen(wj->ls + i), l = kl + (int)strlen(wj->ls + i + kl + 1) + 2;
    memmove(wj->ls + i, wj->ls + i + l, (uint32_t)(web_ls_len - i - l));
    web_ls_len -= l;
}
static JsVal w_lsget(JsVal th, JsVal* a, int n) {
    (void)th;
    char k[128]; js_cstr(n ? a[0] : js_undef(), k, sizeof k);
    int i = ls_find(k);
    return i < 0 ? js_null() : js_str(wj->ls + i + strlen(k) + 1, -1);
}
static JsVal w_lsset(JsVal th, JsVal* a, int n) {
    (void)th;
    char k[128]; js_cstr(n ? a[0] : js_undef(), k, sizeof k);
    int vl; const char* v = js_chars(n > 1 ? a[1] : js_undef(), &vl);
    ls_del(k);
    int kl = (int)strlen(k);
    int nul = 0;
    for (int i = 0; i < vl; i++) nul |= !v[i];
    if (web_ls_len + kl + vl + 2 > web_ls_cap || nul) { js_throw("QuotaExceededError: localStorage is full"); return js_undef(); }
    memcpy(wj->ls + web_ls_len, k, (uint32_t)kl + 1); web_ls_len += kl + 1;
    memcpy(wj->ls + web_ls_len, v, (uint32_t)vl); web_ls_len += vl; wj->ls[web_ls_len++] = 0;
    return js_undef();
}
static JsVal w_lsdel(JsVal th, JsVal* a, int n) { (void)th; char k[128]; js_cstr(n ? a[0] : js_undef(), k, sizeof k); ls_del(k); return js_undef(); }
static JsVal w_lsclear(JsVal th, JsVal* a, int n) { (void)th; (void)a; (void)n; web_ls_len = 0; return js_undef(); }
static JsVal w_lskeys(JsVal th, JsVal* a, int n) {
    (void)th; (void)a; (void)n;
    JsVal r = js_arr();
    for (int i = 0; i < web_ls_len; ) { int kl = (int)strlen(wj->ls + i); js_push(r, js_str(wj->ls + i, kl)); i += kl + (int)strlen(wj->ls + i + kl + 1) + 2; }
    return r;
}

// ---- element methods (th: the element)
#define EL int p = el_pos(th); if (p < 0) return js_undef();
static JsVal e_getattr(JsVal th, JsVal* a, int n) {
    EL char k[48], *v = wj->scratch;
    js_cstr(n ? a[0] : js_undef(), k, sizeof k);
    for (int i = 0; k[i]; i++) k[i] = (char)lc(k[i]);
    if (!doc_attr(p, k, v, (int)sizeof wj->scratch)) return js_null();
    return js_str(v, -1);
}
static void el_set_prop(JsVal th, const char* key, JsVal v);
static JsVal e_setattr(JsVal th, JsVal* a, int n) {
    EL char k[48];
    js_cstr(n ? a[0] : js_undef(), k, sizeof k);
    for (int i = 0; k[i]; i++) k[i] = (char)lc(k[i]);
    if (!strcmp(k, "value") || !strcmp(k, "checked") || !strcmp(k, "id")) { el_set_prop(th, k, n > 1 ? a[1] : js_undef()); return js_undef(); }
    int l; const char* c = js_chars(n > 1 ? a[1] : js_str("", 0), &l);
    char* v = wj->scratch + 32 * 1024;                // the far half: doc_set_attr builds in the near one
    if (l > 32 * 1024 - 8) l = 32 * 1024 - 8;
    memcpy(v, c, (uint32_t)l); v[l] = 0;
    doc_set_attr(p, k, v);
    return js_undef();
}
static JsVal e_remattr(JsVal th, JsVal* a, int n) { EL char k[48]; js_cstr(n ? a[0] : js_undef(), k, sizeof k); for (int i = 0; k[i]; i++) k[i] = (char)lc(k[i]); doc_set_attr(p, k, 0); return js_undef(); }
static JsVal e_hasattr(JsVal th, JsVal* a, int n) { EL char k[48]; int x, y, z, q; js_cstr(n ? a[0] : js_undef(), k, sizeof k); for (int i = 0; k[i]; i++) k[i] = (char)lc(k[i]); return js_bool(doc_attr_at(p, k, &x, &y, &z, &q)); }
// a node to insert: an element (moved), or text
static void el_insert(JsVal what, int at) {
    int c = el_pos(what);
    if (c >= 0) { doc_move(c, at); return; }
    int l; const char* s = js_chars(what, &l);
    doc_put_text(at, at, s, l);
}
static JsVal e_append(JsVal th, JsVal* a, int n) {
    for (int i = 0; i < n; i++) { EL int s; int at = doc_content(p, &s); el_insert(a[i], at); }
    return n ? a[0] : js_undef();
}
static JsVal e_prepend(JsVal th, JsVal* a, int n) {
    for (int i = n - 1; i >= 0; i--) { EL int at; doc_content(p, &at); el_insert(a[i], at); }
    return js_undef();
}
static JsVal e_insertbefore(JsVal th, JsVal* a, int n) {
    int r = n > 1 ? el_pos(a[1]) : -1;
    if (r < 0) return e_append(th, a, n ? 1 : 0);
    el_insert(a[0], r);
    return a[0];
}
static JsVal e_remove(JsVal th, JsVal* a, int n) { (void)a; (void)n; EL doc_move(p, doc_limbo_end()); return js_undef(); }   // kept in the limbo: it can be put back
static JsVal e_removechild(JsVal th, JsVal* a, int n) { if (n) e_remove(a[0], 0, 0); (void)th; return n ? a[0] : js_undef(); }
static JsVal e_replacechild(JsVal th, JsVal* a, int n) { if (n < 2) return js_undef(); JsVal b[2] = { a[0], a[1] }; e_insertbefore(th, b, 2); e_remove(a[1], 0, 0); return a[1]; }
static JsVal e_replacewith(JsVal th, JsVal* a, int n) { EL for (int i = 0; i < n; i++) { p = el_pos(th); el_insert(a[i], p); } e_remove(th, 0, 0); return js_undef(); }
static JsVal e_adjacent(JsVal th, JsVal* a, int n) {
    EL char w[16];
    js_cstr(n ? a[0] : js_undef(), w, sizeof w);
    for (int i = 0; w[i]; i++) w[i] = (char)lc(w[i]);
    int l, at, s; const char* h = js_chars(n > 1 ? a[1] : js_str("", 0), &l);
    if (!strcmp(w, "beforebegin")) at = p;
    else if (!strcmp(w, "afterbegin")) doc_content(p, &at);
    else if (!strcmp(w, "afterend")) at = doc_outer(p);
    else at = doc_content(p, &s);
    doc_splice(at, at, h, l);
    return js_undef();
}
static JsVal e_query(JsVal th, JsVal* a, int n, int first) {
    char sel[256];
    js_cstr(n ? a[0] : js_undef(), sel, sizeof sel);
    int p = js_host_id(th, el_doc) >= 0 ? -1 : el_pos(th), from = 0, to = web_doc_len;
    if (p >= 0) to = doc_content(p, &from);
    return doc_query(sel, from, to, first);
}
static JsVal e_qs(JsVal th, JsVal* a, int n) { return e_query(th, a, n, 1); }
static JsVal e_qsa(JsVal th, JsVal* a, int n) { return e_query(th, a, n, 0); }
static JsVal e_bytag(JsVal th, JsVal* a, int n) { return e_query(th, a, n, 0); }
static JsVal e_byclass(JsVal th, JsVal* a, int n) {
    char c[200], sel[256]; int k = 0;
    js_cstr(n ? a[0] : js_undef(), c, sizeof c);
    for (int i = 0; c[i] && k < 250; i++) { if (c[i] != ' ' && (!i || c[i - 1] == ' ')) sel[k++] = '.'; if (c[i] != ' ') sel[k++] = c[i]; }
    sel[k] = 0;
    JsVal s = js_str(sel, k);
    return e_query(th, &s, 1, 0);
}
static int web_fire(const char* type, int p, int key);
static JsVal e_click(JsVal th, JsVal* a, int n) { (void)a; (void)n; EL web_fire("click", p, 0); return js_undef(); }
static JsVal e_focus(JsVal th, JsVal* a, int n) { (void)a; (void)n; EL if (web_js_dirty) web_rerender(); p = el_pos(th); int k = web_ctl_of(p); if (k >= 0) web_focus = k; return js_undef(); }
static JsVal e_noop(JsVal th, JsVal* a, int n) { (void)th; (void)a; (void)n; return js_undef(); }
static JsVal e_contains(JsVal th, JsVal* a, int n) { EL int o = n ? el_pos(a[0]) : -1; return js_bool(o >= p && o < doc_outer(p)); }
static JsVal e_closest(JsVal th, JsVal* a, int n) {
    EL char sel[256];
    static int anc[96];
    js_cstr(n ? a[0] : js_undef(), sel, sizeof sel);
    int na = doc_ancestors(p, anc, 96);
    if (sel_any(p, anc, na, sel)) return th;
    for (int k = na - 1; k >= 0; k--) if (sel_any(anc[k], anc, k, sel)) return el_val(anc[k]);
    return js_null();
}
static JsVal e_matches(JsVal th, JsVal* a, int n) { EL char sel[256]; static int anc[96]; js_cstr(n ? a[0] : js_undef(), sel, sizeof sel); int na = doc_ancestors(p, anc, 96); return js_bool(sel_any(p, anc, na, sel)); }
static JsVal e_clone(JsVal th, JsVal* a, int n) {
    EL int deep = n && js_truthy(a[0]), at = doc_limbo_end();   // the limbo is after p: p stays where it is
    int e = deep ? doc_outer(p) : doc_tag_end(p);
    JsVal copy = js_str(web_doc + p, e - p);
    int l; const char* c = js_chars(copy, &l);
    doc_splice(at, at, c, l);
    doc_set_attr(at, "id", 0);                        // the copy is a new element
    if (!deep) { char t[16]; doc_name(at, t); int te = doc_tag_end(at); if (!web_is(t, web_void_tags)) { char cl[24]; int k = 0; cl[k++] = '<'; cl[k++] = '/'; for (int i = 0; t[i]; i++) cl[k++] = t[i]; cl[k++] = '>'; doc_splice(te, te, cl, k); } }
    return el_val(at);
}
static JsVal e_rect(JsVal th, JsVal* a, int n) {
    (void)th; (void)a; (void)n;
    JsVal r = js_obj();
    static const char* const k[] = { "top", "left", "right", "bottom", "width", "height", "x", "y", 0 };
    for (int i = 0; k[i]; i++) js_set(r, k[i], js_int(0));
    return r;
}
// classList
static JsVal cl_edit(JsVal th, JsVal* a, int n, int what) {   // 0 add, 1 remove, 2 toggle, 3 contains
    int p = el_pos(th);
    if (p < 0) return js_undef();
    char* cur = wj->scratch + 32 * 1024;
    if (!doc_attr(p, "class", cur, 16 * 1024)) cur[0] = 0;
    int res = 0;
    for (int ai = 0; ai < (what >= 2 ? 1 : n); ai++) {
        char c[64]; int cl = js_cstr(a[ai], c, sizeof c), at = -1;
        for (int i = 0; cur[i]; ) {
            while (cur[i] == ' ') i++;
            int l = 0; while (cur[i + l] && cur[i + l] != ' ') l++;
            if (l == cl && !memcmp(cur + i, c, (uint32_t)l)) { at = i; break; }
            i += l;
        }
        int add = what == 0 || (what == 2 && at < 0 && !(n > 1 && !js_truthy(a[1]))) || (what == 2 && n > 1 && js_truthy(a[1]));
        if (what == 3) return js_bool(at >= 0);
        if (add && at < 0) { int l = (int)strlen(cur); if (l + cl + 2 < 16 * 1024) { if (l) cur[l++] = ' '; memcpy(cur + l, c, (uint32_t)cl + 1); } }
        if (!add && at >= 0) { int e = at + cl; while (cur[e] == ' ') e++; memmove(cur + at, cur + e, strlen(cur + e) + 1); }
        res = add;
    }
    doc_set_attr(el_pos(th), "class", cur);
    return what == 2 ? js_bool(res) : js_undef();
}
static JsVal cl_add(JsVal th, JsVal* a, int n) { return cl_edit(th, a, n, 0); }
static JsVal cl_remove(JsVal th, JsVal* a, int n) { return cl_edit(th, a, n, 1); }
static JsVal cl_toggle(JsVal th, JsVal* a, int n) { return cl_edit(th, a, n, 2); }
static JsVal cl_contains(JsVal th, JsVal* a, int n) { return cl_edit(th, a, n, 3); }
// style: the style="" attribute, one property at a time. key: camelCase or css-name
static void css_name(const char* key, char* out) {
    int k = 0;
    for (int i = 0; key[i] && k < 46; i++) { if (key[i] >= 'A' && key[i] <= 'Z') { out[k++] = '-'; out[k++] = (char)(key[i] + 32); } else out[k++] = key[i]; }
    out[k] = 0;
}
// finds property `name` in a style text: [*a, *b) the whole "name: value;" part, the value in [*va, *vb). 0 = not there
static int css_find(const char* s, const char* name, int* a, int* b, int* va, int* vb) {
    int nl = (int)strlen(name);
    for (int i = 0; s[i]; ) {
        while (s[i] == ' ' || s[i] == ';') i++;
        int st = i;
        while (s[i] && s[i] != ':' && s[i] != ';') i++;
        int ne = i;
        while (ne > st && s[ne - 1] == ' ') ne--;
        if (s[i] != ':') continue;
        i++;
        while (s[i] == ' ') i++;
        int v0 = i;
        while (s[i] && s[i] != ';') i++;
        int v1 = i;
        while (v1 > v0 && s[v1 - 1] == ' ') v1--;
        if (s[i] == ';') i++;
        if (ne - st == nl) { int k = 0; while (k < nl && lc(s[st + k]) == name[k]) k++; if (k == nl) { *a = st; *b = i; *va = v0; *vb = v1; return 1; } }
    }
    return 0;
}
static JsVal st_get(int p, const char* key) {
    char nm[48], *s = wj->scratch + 32 * 1024;
    int a, b, va, vb;
    if (!doc_attr(p, "style", s, 16 * 1024)) s[0] = 0;
    if (!strcmp(key, "cssText")) return js_str(s, -1);
    css_name(key, nm);
    if (!css_find(s, nm, &a, &b, &va, &vb)) return js_str("", 0);
    return js_str(s + va, vb - va);
}
static void st_set(int p, const char* key, JsVal v) {
    char nm[48], *s = wj->scratch + 32 * 1024;
    int a, b, va, vb, l;
    const char* vs = js_chars(v, &l);
    if (!strcmp(key, "cssText")) { char* t = wj->scratch + 48 * 1024; if (l > 16000) l = 16000; memcpy(t, vs, (uint32_t)l); t[l] = 0; doc_set_attr(p, "style", t); return; }
    if (!doc_attr(p, "style", s, 15 * 1024)) s[0] = 0;
    css_name(key, nm);
    if (css_find(s, nm, &a, &b, &va, &vb)) memmove(s + a, s + b, strlen(s + b) + 1);
    int n = (int)strlen(s);
    while (n && (s[n - 1] == ' ' || s[n - 1] == ';')) n--;
    s[n] = 0;
    if (l && n + (int)strlen(nm) + l + 4 < 15 * 1024) {
        if (n) { s[n++] = ';'; s[n++] = ' '; }
        memcpy(s + n, nm, strlen(nm)); n += (int)strlen(nm);
        s[n++] = ':'; s[n++] = ' ';
        for (int i = 0; i < l; i++) s[n++] = vs[i] == '"' ? '\'' : vs[i];
        s[n] = 0;
    }
    doc_set_attr(p, "style", s[0] ? s : 0);
}
static JsVal st_setprop(JsVal th, JsVal* a, int n) { int p = el_pos(th); char k[48]; if (p < 0 || n < 2) return js_undef(); js_cstr(a[0], k, sizeof k); st_set(p, k, a[1]); return js_undef(); }
static JsVal st_getprop(JsVal th, JsVal* a, int n) { int p = el_pos(th); char k[48]; if (p < 0 || !n) return js_str("", 0); js_cstr(a[0], k, sizeof k); return st_get(p, k); }
static JsVal st_remprop(JsVal th, JsVal* a, int n) { int p = el_pos(th); char k[48]; if (p < 0 || !n) return js_undef(); js_cstr(a[0], k, sizeof k); st_set(p, k, js_str("", 0)); return js_undef(); }

// ---- document
static JsVal d_byid(JsVal th, JsVal* a, int n) { (void)th; char id[64]; js_cstr(n ? a[0] : js_undef(), id, sizeof id); int p = doc_find_id(id, 1); return p < 0 ? js_null() : el_val(p); }
static JsVal d_byname(JsVal th, JsVal* a, int n) { (void)th; char v[64], sel[96]; int k = 0; sel[0] = 0; js_cstr(n ? a[0] : js_undef(), v, sizeof v); sb_str(sel, &k, "[name=\""); sb_str(sel, &k, v); sb_str(sel, &k, "\"]"); return doc_query(sel, 0, web_doc_len, 0); }
static JsVal d_create(JsVal th, JsVal* a, int n) {
    (void)th;
    char t[24], b[64]; int k = 0;
    js_cstr(n ? a[0] : js_str("div", 3), t, sizeof t);
    for (int i = 0; t[i]; i++) t[i] = d_alnum(t[i]) ? (char)lc(t[i]) : 0;
    if (!t[0]) strcpy(t, "div");
    sb_str(b, &k, "<"); sb_str(b, &k, t); sb_str(b, &k, ">");
    if (!web_is(t, web_void_tags)) { sb_str(b, &k, "</"); sb_str(b, &k, t); sb_str(b, &k, ">"); }
    int at = doc_limbo_end();
    doc_splice(at, at, b, k);
    return el_val(at);
}
static JsVal d_text(JsVal th, JsVal* a, int n) {      // shortcut: a text node is a <span> holding the text
    JsVal s = js_str("span", 4), e = d_create(th, &s, 1);
    int p = el_pos(e), c;
    int l; const char* txt = js_chars(n ? a[0] : js_str("", 0), &l);
    doc_content(p, &c);
    doc_put_text(c, c, txt, l);
    return e;
}
static JsVal d_write(JsVal th, JsVal* a, int n) {
    (void)th;
    for (int i = 0; i < n; i++) {
        int l; const char* s = js_chars(a[i], &l);
        if (web_js_wpos >= 0) doc_splice(web_js_wpos, web_js_wpos, s, l);   // while the page loads: after the running script
        else { doc_splice(0, web_doc_len, s, l); web_js_wpos = web_doc_len; }   // afterwards: a new page
    }
    return js_undef();
}
static JsVal d_writeln(JsVal th, JsVal* a, int n) { d_write(th, a, n); JsVal nl = js_str("\n", 1); return d_write(th, &nl, 1); }
static JsVal d_hasfocus(JsVal th, JsVal* a, int n) { (void)th; (void)a; (void)n; return js_bool(1); }
static JsVal l_reload(JsVal th, JsVal* a, int n) { (void)th; (void)a; (void)n; strcpy(web_js_nav, web_cur); return js_undef(); }
static JsVal l_assign(JsVal th, JsVal* a, int n) { return w_open(th, a, n); }
static JsVal l_tostring(JsVal th, JsVal* a, int n) { (void)th; (void)a; (void)n; return js_str(web_cur, -1); }

static const struct { const char* name; js_native_fn f; int kinds; } web_methods[] = {   // kinds: bits of 1 << el_*
    { "getAttribute", e_getattr, 1 << el_el }, { "setAttribute", e_setattr, 1 << el_el }, { "removeAttribute", e_remattr, 1 << el_el },
    { "hasAttribute", e_hasattr, 1 << el_el }, { "appendChild", e_append, 1 << el_el }, { "append", e_append, 1 << el_el },
    { "prepend", e_prepend, 1 << el_el }, { "insertBefore", e_insertbefore, 1 << el_el }, { "remove", e_remove, 1 << el_el },
    { "removeChild", e_removechild, 1 << el_el }, { "replaceChild", e_replacechild, 1 << el_el }, { "replaceWith", e_replacewith, 1 << el_el },
    { "insertAdjacentHTML", e_adjacent, 1 << el_el }, { "querySelector", e_qs, 1 << el_el | 1 << el_doc },
    { "querySelectorAll", e_qsa, 1 << el_el | 1 << el_doc }, { "getElementsByTagName", e_bytag, 1 << el_el | 1 << el_doc },
    { "getElementsByClassName", e_byclass, 1 << el_el | 1 << el_doc }, { "click", e_click, 1 << el_el }, { "focus", e_focus, 1 << el_el },
    { "blur", e_noop, 1 << el_el }, { "select", e_noop, 1 << el_el }, { "scrollIntoView", e_noop, 1 << el_el },
    { "contains", e_contains, 1 << el_el }, { "closest", e_closest, 1 << el_el }, { "matches", e_matches, 1 << el_el },
    { "cloneNode", e_clone, 1 << el_el }, { "getBoundingClientRect", e_rect, 1 << el_el },
    { "add", cl_add, 1 << el_cls }, { "remove", cl_remove, 1 << el_cls }, { "toggle", cl_toggle, 1 << el_cls }, { "contains", cl_contains, 1 << el_cls },
    { "setProperty", st_setprop, 1 << el_style }, { "getPropertyValue", st_getprop, 1 << el_style }, { "removeProperty", st_remprop, 1 << el_style },
    { "getElementById", d_byid, 1 << el_doc }, { "getElementsByName", d_byname, 1 << el_doc }, { "createElement", d_create, 1 << el_doc },
    { "createTextNode", d_text, 1 << el_doc }, { "createDocumentFragment", d_create, 1 << el_doc }, { "write", d_write, 1 << el_doc },
    { "writeln", d_writeln, 1 << el_doc }, { "open", e_noop, 1 << el_doc }, { "close", e_noop, 1 << el_doc }, { "hasFocus", d_hasfocus, 1 << el_doc },
    { "reload", l_reload, 1 << el_loc }, { "assign", l_assign, 1 << el_loc }, { "replace", l_assign, 1 << el_loc }, { "toString", l_tostring, 1 << el_loc },
    { 0, 0, 0 } };
static JsVal web_method_fn[64];
static const char* const web_attr_props[] = { "href", "src", "title", "alt", "type", "name", "placeholder", "action", "method",
    "rel", "target", "lang", "width", "height", "for", "min", "max", "step", "pattern", "role", "content", 0 };

static int el_get(JsVal th, int p, const char* key, JsVal* out) {
    char t[16];
    if (!strcmp(key, "tagName") || !strcmp(key, "nodeName")) {
        doc_name(p, t);
        for (int i = 0; t[i]; i++) if (t[i] >= 'a' && t[i] <= 'z') t[i] -= 32;
        *out = js_str(t, -1); return 1;
    }
    if (!strcmp(key, "id") || !strcmp(key, "className")) {
        char* v = wj->scratch;
        if (!doc_attr(p, key[0] == 'i' ? "id" : "class", v, 4096)) v[0] = 0;
        if (key[0] == 'i' && !memcmp(v, "__js", 4)) v[0] = 0;   // an id kittix made up
        *out = js_str(v, -1); return 1;
    }
    if (!strcmp(key, "innerHTML") || !strcmp(key, "outerHTML")) { int a, c = doc_content(p, &a); *out = key[0] == 'i' ? doc_slice(a, c) : doc_slice(p, doc_outer(p)); return 1; }
    if (!strcmp(key, "textContent") || !strcmp(key, "innerText")) { int a, c = doc_content(p, &a); *out = doc_text(a, c); return 1; }
    if (!strcmp(key, "value") || !strcmp(key, "checked") || !strcmp(key, "selectedIndex")) {
        if (web_js_dirty) { web_rerender(); p = el_pos(th); }
        int k = web_ctl_of(p);
        if (k < 0) { char* v = wj->scratch; if (key[0] == 'c') { *out = js_bool(doc_attr(p, "checked", v, 8)); return 1; } if (!doc_attr(p, "value", v, 4096)) v[0] = 0; *out = js_str(v, -1); return 1; }
        if (key[0] == 'c') *out = js_bool(web_ctls[k].checked);
        else if (key[0] == 's') *out = js_int(web_ctls[k].sel);
        else *out = js_str(web_ctls[k].type == f_select ? (web_ctls[k].nopt ? web_opt(k, web_ctls[k].sel, 0) : "") : web_fval[k], -1);
        return 1;
    }
    if (!strcmp(key, "style")) { *out = js_host(el_style, js_host_id(th, el_el)); return 1; }
    if (!strcmp(key, "classList")) { *out = js_host(el_cls, js_host_id(th, el_el)); return 1; }
    if (!strcmp(key, "parentElement") || !strcmp(key, "parentNode")) { *out = el_val(el_parent(p)); return 1; }
    if (!strcmp(key, "children") || !strcmp(key, "childNodes")) { *out = el_children(p, 0); return 1; }
    if (!strcmp(key, "firstElementChild") || !strcmp(key, "firstChild")) { *out = el_children(p, 1); return 1; }
    if (!strcmp(key, "lastElementChild") || !strcmp(key, "lastChild")) { *out = el_children(p, 2); return 1; }
    if (!strcmp(key, "nextElementSibling") || !strcmp(key, "nextSibling")) { *out = el_sibling(p, 1); return 1; }
    if (!strcmp(key, "previousElementSibling") || !strcmp(key, "previousSibling")) { *out = el_sibling(p, -1); return 1; }
    if (!strcmp(key, "childElementCount")) { *out = js_get(el_children(p, 0), "length"); return 1; }
    if (!strcmp(key, "nodeType")) { *out = js_int(1); return 1; }
    if (!strcmp(key, "ownerDocument")) { *out = web_docv; return 1; }
    if (!strcmp(key, "disabled") || !strcmp(key, "hidden") || !strcmp(key, "readOnly") || !strcmp(key, "required")) {
        int x, y, z, q; char nm[16]; int k = 0; for (; key[k]; k++) nm[k] = (char)lc(key[k]); nm[k] = 0;
        *out = js_bool(doc_attr_at(p, nm, &x, &y, &z, &q)); return 1;
    }
    if (!strcmp(key, "offsetWidth") || !strcmp(key, "offsetHeight") || !strcmp(key, "clientWidth") || !strcmp(key, "clientHeight") ||
        !strcmp(key, "offsetTop") || !strcmp(key, "offsetLeft") || !strcmp(key, "scrollTop") || !strcmp(key, "scrollHeight")) { *out = js_int(0); return 1; }
    for (int i = 0; web_attr_props[i]; i++) {
        if (strcmp(key, web_attr_props[i]) && !(!strcmp(key, "htmlFor") && !strcmp(web_attr_props[i], "for"))) continue;
        char* v = wj->scratch;
        if (!doc_attr(p, web_attr_props[i], v, 4096)) v[0] = 0;
        if (!strcmp(key, "href") && v[0]) { char r[256]; web_resolve(v, r); if (r[0]) { *out = js_str(r, -1); return 1; } }
        *out = js_str(v, -1); return 1;
    }
    return 0;
}
static void el_set_prop(JsVal th, const char* key, JsVal v) {
    int p = el_pos(th), l, a, c;
    if (p < 0) return;
    const char* s;
    if (!strcmp(key, "innerHTML")) { s = js_chars(v, &l); c = doc_content(p, &a); doc_splice(a, c, s, l); return; }
    if (!strcmp(key, "outerHTML")) { s = js_chars(v, &l); doc_splice(p, doc_outer(p), s, l); return; }
    if (!strcmp(key, "textContent") || !strcmp(key, "innerText")) { s = js_chars(v, &l); c = doc_content(p, &a); doc_put_text(a, c, s, l); return; }
    if (!strcmp(key, "id")) {
        char id[48]; js_cstr(v, id, sizeof id);
        doc_set_attr(p, "id", id);
        int h = js_host_id(th, el_el);
        if (h >= 0) strcpy(wj->el_id[h], id);
        return;
    }
    if (!strcmp(key, "className")) { char* b = wj->scratch + 32 * 1024; js_cstr(v, b, 16 * 1024); doc_set_attr(p, "class", b); return; }
    if (!strcmp(key, "value") || !strcmp(key, "checked") || !strcmp(key, "selectedIndex")) {
        if (web_js_dirty) { web_rerender(); p = el_pos(th); }
        int k = web_ctl_of(p);
        if (k < 0) { if (key[0] == 'c') doc_set_attr(p, "checked", js_truthy(v) ? "" : 0); else { char* b = wj->scratch + 32 * 1024; js_cstr(v, b, 16 * 1024); doc_set_attr(p, "value", b); } return; }
        if (key[0] == 'c') {
            if (js_truthy(v) && web_ctls[k].type == f_radio)
                for (int j = 0; j < web_nctls; j++) if (web_ctls[j].type == f_radio && web_ctls[j].form == web_ctls[k].form && !strcmp(web_hrefs + web_ctls[j].name, web_hrefs + web_ctls[k].name)) web_ctls[j].checked = 0;
            web_ctls[k].checked = js_truthy(v);
        } else if (key[0] == 's' || web_ctls[k].type == f_select) {
            int sel = key[0] == 's' ? (int)js_toint(v) : -1;
            if (key[0] != 's') { char want[web_fval_len]; js_cstr(v, want, sizeof want); for (int j = 0; j < web_ctls[k].nopt; j++) if (!strcmp(web_opt(k, j, 0), want)) sel = j; }
            if (sel >= 0 && sel < web_ctls[k].nopt) web_ctls[k].sel = sel;
        } else js_cstr(v, web_fval[k], web_fval_len);
        struct Win* w = web_win();
        if (w) inv_win(w);
        return;
    }
    if (!strcmp(key, "disabled") || !strcmp(key, "hidden") || !strcmp(key, "readOnly") || !strcmp(key, "required")) {
        char nm[16]; int k = 0; for (; key[k]; k++) nm[k] = (char)lc(key[k]); nm[k] = 0;
        doc_set_attr(p, nm, js_truthy(v) ? "" : 0);
        return;
    }
    if (!strcmp(key, "style")) { st_set(p, "cssText", v); return; }
    for (int i = 0; web_attr_props[i]; i++)
        if (!strcmp(key, web_attr_props[i]) || (!strcmp(key, "htmlFor") && !strcmp(web_attr_props[i], "for"))) {
            char* b = wj->scratch + 32 * 1024; js_cstr(v, b, 16 * 1024); doc_set_attr(p, web_attr_props[i], b); return;
        }
}
static int el_settable(const char* key) {
    static const char* const k[] = { "innerHTML", "outerHTML", "textContent", "innerText", "id", "className", "value", "checked",
        "selectedIndex", "disabled", "hidden", "readOnly", "required", "style", "htmlFor", 0 };
    if (web_is(key, k)) return 1;
    for (int i = 0; web_attr_props[i]; i++) if (!strcmp(key, web_attr_props[i])) return 1;
    return 0;
}

int js_host_get(int kind, int id, const char* key, JsVal* out) {
    if (!web_js_on) return 0;
    for (int i = 0; web_methods[i].name; i++) if ((web_methods[i].kinds >> kind & 1) && !strcmp(key, web_methods[i].name)) { *out = web_method_fn[i]; return 1; }
    if ((kind == el_el || kind == el_doc) && (!strcmp(key, "addEventListener") || !strcmp(key, "removeEventListener") || !strcmp(key, "dispatchEvent"))) {
        *out = js_get(js_global(), key[0] == 'a' ? "__add" : key[0] == 'r' ? "__rem" : "__dispatchEvent");
        return 1;
    }
    if (kind == el_el) { int p = doc_find_id(wj->el_id[id], 0); if (p < 0) return 0; return el_get(wj->el_obj[id], p, key, out); }
    if (kind == el_style) { int p = doc_find_id(wj->el_id[id], 0); if (p < 0) return 0; *out = st_get(p, key); return 1; }
    if (kind == el_cls) {
        if (strcmp(key, "value") && strcmp(key, "length")) return 0;
        int p = doc_find_id(wj->el_id[id], 0); char* v = wj->scratch;
        if (p < 0 || !doc_attr(p, "class", v, 4096)) v[0] = 0;
        if (key[0] == 'v') { *out = js_str(v, -1); return 1; }
        int c = 0; for (int i = 0; v[i]; i++) if (v[i] != ' ' && (!i || v[i - 1] == ' ')) c++;
        *out = js_int(c); return 1;
    }
    if (kind == el_doc) {
        if (!strcmp(key, "body") || !strcmp(key, "head") || !strcmp(key, "activeElement")) { *out = el_val(doc_body()); return 1; }
        if (!strcmp(key, "documentElement")) { int p = doc_find_tag("html"); *out = el_val(p >= 0 ? p : doc_body()); return 1; }
        if (!strcmp(key, "title")) { *out = js_str(web_title, -1); return 1; }
        if (!strcmp(key, "readyState")) { *out = js_str(web_js_loaded ? "complete" : "loading", -1); return 1; }
        if (!strcmp(key, "URL") || !strcmp(key, "documentURI")) { *out = js_str(web_cur, -1); return 1; }
        if (!strcmp(key, "location")) { *out = web_locv; return 1; }
        if (!strcmp(key, "referrer") || !strcmp(key, "cookie")) { *out = js_get(js_global(), key[0] == 'c' ? "__cookie" : "__ref"); return 1; }
        if (!strcmp(key, "defaultView")) { *out = js_global(); return 1; }
        if (!strcmp(key, "forms")) { JsVal s = js_str("form", 4); *out = e_query(web_docv, &s, 1, 0); return 1; }
        if (!strcmp(key, "images") || !strcmp(key, "links")) { JsVal s = js_str(key[0] == 'i' ? "img" : "a[href]", -1); *out = e_query(web_docv, &s, 1, 0); return 1; }
        return 0;
    }
    if (kind == el_loc) {
        const char* u = web_cur;
        int sec = !memcmp(u, "https://", 8), hs = !memcmp(u, "http://", 7) ? 7 : sec ? 8 : 0, he = hs, q, h;
        while (u[he] && u[he] != '/' && u[he] != '?' && u[he] != '#') he++;
        for (q = he; u[q] && u[q] != '?' && u[q] != '#'; q++) { }
        for (h = q; u[h] && u[h] != '#'; h++) { }
        if (!strcmp(key, "href")) { *out = js_str(u, -1); return 1; }
        if (!strcmp(key, "protocol")) { *out = js_str(sec ? "https:" : hs ? "http:" : "about:", -1); return 1; }
        if (!strcmp(key, "host") || !strcmp(key, "hostname")) { *out = js_str(u + hs, he - hs); return 1; }
        if (!strcmp(key, "origin")) { *out = js_str(u, he); return 1; }
        if (!strcmp(key, "pathname")) { *out = he == q ? js_str("/", 1) : js_str(u + he, q - he); return 1; }
        if (!strcmp(key, "search")) { *out = js_str(u + q, h - q); return 1; }
        if (!strcmp(key, "hash")) { *out = js_str(u + h, -1); return 1; }
        if (!strcmp(key, "port")) { *out = js_str("", 0); return 1; }
    }
    return 0;
}
int js_host_set(int kind, int id, const char* key, JsVal v) {
    if (!web_js_on) return 0;
    if (kind == el_el) { if (!el_settable(key)) return 0; el_set_prop(wj->el_obj[id], key, v); return 1; }
    if (kind == el_style) { int p = doc_find_id(wj->el_id[id], 0); if (p >= 0) st_set(p, key, v); return 1; }
    if (kind == el_cls && !strcmp(key, "value")) { int p = doc_find_id(wj->el_id[id], 0); char* b = wj->scratch + 32 * 1024; js_cstr(v, b, 16 * 1024); if (p >= 0) doc_set_attr(p, "class", b); return 1; }
    if (kind == el_doc) {
        if (!strcmp(key, "title")) { js_cstr(v, web_title, sizeof web_title); struct Win* w = web_win(); if (w) web_title_set(w); return 1; }
        if (!strcmp(key, "cookie")) {             // shortcut: cookies stay in the page, never sent to the server
            JsVal old = js_get(js_global(), "__cookie");
            int l; const char* c = js_chars(v, &l);
            int e = 0; while (e < l && c[e] != ';') e++;
            JsVal add = js_str(c, e);
            int ol; js_chars(old, &ol);
            if (ol) { JsVal sep = js_str("; ", 2); int a1, a2, a3; const char* o1 = js_chars(old, &a1); const char* o2 = js_chars(sep, &a2); const char* o3 = js_chars(add, &a3);
                char* b = wj->scratch; int n = 0; if (a1 + a2 + a3 < 4000) { memcpy(b, o1, (uint32_t)a1); n += a1; memcpy(b + n, o2, (uint32_t)a2); n += a2; memcpy(b + n, o3, (uint32_t)a3); n += a3; add = js_str(b, n); } }
            js_set(js_global(), "__cookie", add);
            return 1;
        }
        if (!strcmp(key, "location") || !strcmp(key, "URL")) { char h[256]; js_cstr(v, h, sizeof h); web_resolve(h, web_js_nav); return 1; }
        return 0;
    }
    if (kind == el_loc) {
        char h[256];
        if (!strcmp(key, "href")) { js_cstr(v, h, sizeof h); web_resolve(h, web_js_nav); return 1; }
        if (!strcmp(key, "hash")) return 1;
        if (!strcmp(key, "search")) { char q[256]; int n = 0; js_cstr(v, h, sizeof h); q[0] = 0; for (int i = 0; web_cur[i] && web_cur[i] != '?' && web_cur[i] != '#'; i++) q[n++] = web_cur[i]; q[n] = 0; if (h[0] != '?') web_cat(q, "?"); web_cat(q, h); strcpy(web_js_nav, q); return 1; }
    }
    return 0;
}

// what pages expect besides the language itself. events run through __fire / __dispatch
static const char web_prelude[] =
    "var navigator = { userAgent: 'Mozilla/5.0 (kittix) kittix-web', appName: 'Netscape', appVersion: '5.0', language: 'en-US',"
    "  languages: ['en-US'], platform: 'kittix', vendor: '', cookieEnabled: true, onLine: true, maxTouchPoints: 0 };\n"
    "var screen = { width: innerWidth, height: innerHeight, availWidth: innerWidth, availHeight: innerHeight, colorDepth: 32 };\n"
    "var history = { length: 1, state: null, back() { __back(); }, forward() {}, go(n) { if (n < 0) __back(); }, pushState() {}, replaceState() {} };\n"
    "var __t0 = Date.now(), __cookie = '', __ref = '';\n"
    "var performance = { now() { return Date.now() - __t0; } };\n"
    "var devicePixelRatio = 1, scrollX = 0, scrollY = 0, pageXOffset = 0, pageYOffset = 0, frames = [], name = '', closed = false;\n"
    "var localStorage = { getItem: k => __lsget(k), setItem: (k, v) => __lsset(k, v), removeItem: k => __lsdel(k), clear: () => __lsclear(), key: i => __lskeys()[i] ?? null };\n"
    "var sessionStorage = { __d: {}, getItem(k) { return k in this.__d ? this.__d[k] : null; }, setItem(k, v) { this.__d[k] = String(v); },"
    "  removeItem(k) { delete this.__d[k]; }, clear() { this.__d = {}; }, key(i) { return Object.keys(this.__d)[i] ?? null; } };\n"
    "function getComputedStyle(e) { return e.style; }\n"
    "function matchMedia(q) { return { matches: false, media: q, addListener() {}, removeListener() {}, addEventListener() {}, removeEventListener() {} }; }\n"
    "function __add(t, f) { if (typeof f !== 'function' && !(f && f.handleEvent)) return; const l = this.__l || (this.__l = {}); (l[t] || (l[t] = [])).push(f); }\n"
    "function __rem(t, f) { const l = this.__l && this.__l[t]; if (l) { const i = l.indexOf(f); if (i >= 0) l.splice(i, 1); } }\n"
    "function addEventListener(t, f) { __add.call(window, t, f); }\n"
    "function removeEventListener(t, f) { __rem.call(window, t, f); }\n"
    "function __dispatch(path, ev) {\n"
    "  if (!ev.target) ev.target = path[0];\n"
    "  for (const el of path) {\n"
    "    ev.currentTarget = el;\n"
    "    const slot = el['on' + ev.type];\n"
    "    if (typeof slot === 'function') { if (slot.call(el, ev) === false) ev.preventDefault(); }\n"
    "    else if (el.getAttribute) { const code = el.getAttribute('on' + ev.type); if (code && new Function('event', code).call(el, ev) === false) ev.preventDefault(); }\n"
    "    const l = el.__l && el.__l[ev.type];\n"
    "    if (l) for (const f of l.slice()) { if (typeof f === 'function') f.call(el, ev); else f.handleEvent(ev); if (ev.__now) break; }\n"
    "    if (ev.__stop || !ev.bubbles) break;\n"
    "  }\n"
    "  return ev.defaultPrevented;\n"
    "}\n"
    "function Event(type, o) { this.type = type; this.bubbles = !!(o && o.bubbles); this.defaultPrevented = false; this.detail = o && o.detail; }\n"
    "Event.prototype.preventDefault = function () { this.defaultPrevented = true; };\n"
    "Event.prototype.stopPropagation = function () { this.__stop = true; };\n"
    "Event.prototype.stopImmediatePropagation = function () { this.__stop = this.__now = true; };\n"
    "var CustomEvent = Event, KeyboardEvent = Event, MouseEvent = Event;\n"
    "function __dispatchEvent(ev) { const p = [this]; return !__dispatch(p, ev); }\n"
    "function __fire(type, path, key, code) {\n"
    "  const ev = new Event(type, { bubbles: type !== 'load' && type !== 'focus' });\n"
    "  ev.key = key; ev.code = key; ev.keyCode = ev.which = ev.charCode = code; ev.button = 0; ev.buttons = 0;\n"
    "  ev.clientX = ev.clientY = ev.pageX = ev.pageY = ev.offsetX = ev.offsetY = 0;\n"
    "  ev.ctrlKey = ev.shiftKey = ev.altKey = ev.metaKey = ev.repeat = false; ev.isTrusted = true; ev.timeStamp = performance.now();\n"
    "  return __dispatch(path, ev);\n"
    "}\n"
    "function Promise(ex) {\n"
    "  const p = this; p.__s = 0; p.__cb = [];\n"
    "  const settle = (s, v) => { if (p.__s) return; if (s === 1 && v && typeof v.then === 'function') { v.then(x => settle(1, x), e => settle(2, e)); return; }\n"
    "    p.__s = s; p.__v = v; setTimeout(() => { for (const c of p.__cb) c(); }, 0); };\n"
    "  try { ex(v => settle(1, v), e => settle(2, e)); } catch (e) { settle(2, e); }\n"
    "}\n"
    "Promise.prototype.then = function (f, r) {\n"
    "  const p = this;\n"
    "  return new Promise((res, rej) => {\n"
    "    const run = () => { try { if (p.__s === 1) res(typeof f === 'function' ? f(p.__v) : p.__v); else if (typeof r === 'function') res(r(p.__v)); else rej(p.__v); } catch (e) { rej(e); } };\n"
    "    if (p.__s) setTimeout(run, 0); else p.__cb.push(run);\n"
    "  });\n"
    "};\n"
    "Promise.prototype.catch = function (r) { return this.then(undefined, r); };\n"
    "Promise.prototype.finally = function (f) { return this.then(v => { f(); return v; }, e => { f(); throw e; }); };\n"
    "Promise.resolve = v => v instanceof Promise ? v : new Promise(r => r(v));\n"
    "Promise.reject = e => new Promise((_, r) => r(e));\n"
    "Promise.all = a => new Promise((res, rej) => { const out = []; let n = a.length; if (!n) res(out);\n"
    "  a.forEach((x, i) => Promise.resolve(x).then(v => { out[i] = v; if (--n === 0) res(out); }, rej)); });\n"
    "Promise.race = a => new Promise((res, rej) => a.forEach(x => Promise.resolve(x).then(res, rej)));\n"
    "function queueMicrotask(f) { setTimeout(f, 0); }\n"
    "function fetch() { return Promise.reject(new TypeError('kittix: scripts can\\'t load things from the network')); }\n"
    "function XMLHttpRequest() { this.readyState = 0; this.status = 0; }\n"
    "XMLHttpRequest.prototype.open = function () { this.readyState = 1; };\n"
    "XMLHttpRequest.prototype.setRequestHeader = function () {};\n"
    "XMLHttpRequest.prototype.send = function () { const x = this; setTimeout(() => { x.readyState = 4; if (x.onerror) x.onerror(new Event('error')); if (x.onreadystatechange) x.onreadystatechange(); }, 0); };\n"
    "function Image() { return document.createElement('img'); }\n"
    "var cancelAnimationFrame = clearTimeout;\n";

// a fresh realm for the page: the built-in objects, then window / document / location and the prelude
static int web_js_globals(void) {
    struct Win* w = web_win();
    JsVal g = js_global();
    static const struct { const char* n; js_native_fn f; } fns[] = {
        { "alert", w_alert }, { "confirm", w_confirm }, { "prompt", w_prompt }, { "setTimeout", w_settimeout },
        { "setInterval", w_setinterval }, { "clearTimeout", w_cleartimer }, { "clearInterval", w_cleartimer },
        { "requestAnimationFrame", w_raf }, { "scrollTo", w_scrollto }, { "scroll", w_scrollto }, { "scrollBy", w_scrollby },
        { "open", w_open }, { "print", e_noop }, { "focus", e_noop }, { "blur", e_noop }, { "__back", w_back },
        { "__lsget", w_lsget }, { "__lsset", w_lsset }, { "__lsdel", w_lsdel }, { "__lsclear", w_lsclear }, { "__lskeys", w_lskeys },
        { 0, 0 } };
    for (int i = 0; fns[i].n; i++) js_set(g, fns[i].n, js_native(fns[i].n, fns[i].f));
    for (int i = 0; web_methods[i].name; i++) web_method_fn[i] = js_native(web_methods[i].name, web_methods[i].f);
    web_docv = js_host(el_doc, 0);
    web_locv = js_host(el_loc, 0);
    js_set(g, "document", web_docv);
    js_set(g, "location", web_locv);
    js_set(g, "innerWidth", js_int(w ? web_cols(w) * 8 : 800));
    js_set(g, "innerHeight", js_int(w ? web_view_rows(w) * 16 : 600));
    js_set(g, "outerWidth", js_int(w ? cl_w(w) : 800));
    js_set(g, "outerHeight", js_int(w ? cl_h(w) : 600));
    JsVal r;
    if (js_eval(web_prelude, (int)sizeof web_prelude - 1, &r)) { web_js_err(); return 0; }
    return 1;
}

// ---- running
// renders web_doc again, keeping what the person typed, the images already loaded and the focus
static void web_rerender(void) {
    // elements with handlers in their attributes (onclick="...") need an id, so clicks can find them
    char t[16];
    for (int i = doc_next(0); i >= 0; ) {
        if (web_doc[i + 1] == '/') { i = doc_next(doc_tag_end(i)); continue; }
        doc_name(i, t);
        int e = doc_tag_end(i), x, y, z, q, has_on = 0;
        for (int j = i + 1; j + 3 < e && !has_on; j++)
            has_on = (web_doc[j - 1] == ' ' || web_doc[j - 1] == '\n' || web_doc[j - 1] == '\t') && lc(web_doc[j]) == 'o' && lc(web_doc[j + 1]) == 'n' && lc(web_doc[j + 2]) >= 'a' && lc(web_doc[j + 2]) <= 'z';
        if (has_on && !doc_attr_at(i, "id", &x, &y, &z, &q)) { char id[24]; int n = 0; id[0] = 0; sb_str(id, &n, "__js"); sb_num(id, &n, (uint32_t)web_js_ids++); doc_set_attr(i, "id", id); }
        i = doc_next(doc_skip(i, t, 0));
    }
    int nimg = web_nimgs, nctl = web_nctls, focus = web_focus;
    for (int k = 0; k < nimg; k++) {
        const char* src = web_hrefs + web_imgs[k].src;
        uint32_t h = 2166136261u;
        while (*src) h = (h ^ (uint8_t)*src++) * 16777619u;
        wj->img_keep[k].hash = h; wj->img_keep[k].st = web_imgs[k].state;
        wj->img_keep[k].w = web_imgs[k].w; wj->img_keep[k].h = web_imgs[k].h; wj->img_keep[k].px = web_imgs[k].px;
    }
    for (int k = 0; k < nctl; k++) {
        int l = 0; const char* nm = web_hrefs + web_ctls[k].name;
        while (nm[l] && l < 47) { wj->ctl_keep[k].name[l] = nm[l]; l++; }
        wj->ctl_keep[k].name[l] = 0;
        wj->ctl_keep[k].type = web_ctls[k].type; wj->ctl_keep[k].checked = web_ctls[k].checked; wj->ctl_keep[k].sel = web_ctls[k].sel;
        memcpy(wj->ctl_keep[k].val, web_fval[k], web_fval_len);
    }
    web_js_dirty = 0;
    web_again = 1;
    web_html(web_doc, web_doc_len);
    web_again = 0;
    web_render_gen++;
    for (int k = 0; k < web_nimgs; k++) {
        const char* src = web_hrefs + web_imgs[k].src;
        uint32_t h = 2166136261u;
        while (*src) h = (h ^ (uint8_t)*src++) * 16777619u;
        for (int j = 0; j < nimg; j++) if (wj->img_keep[j].hash == h && wj->img_keep[j].st) {
            web_imgs[k].state = wj->img_keep[j].st; web_imgs[k].px = wj->img_keep[j].px;
            web_imgs[k].w = wj->img_keep[j].w; web_imgs[k].h = wj->img_keep[j].h;
            break;
        }
    }
    for (int k = 0, from = 0; k < web_nctls; k++) {   // the same name and kind, in the same order
        for (int j = from; j < nctl; j++) {
            if (wj->ctl_keep[j].type != web_ctls[k].type || strcmp(wj->ctl_keep[j].name, web_hrefs + web_ctls[k].name)) continue;
            memcpy(web_fval[k], wj->ctl_keep[j].val, web_fval_len);
            web_ctls[k].checked = wj->ctl_keep[j].checked;
            if (wj->ctl_keep[j].sel < web_ctls[k].nopt) web_ctls[k].sel = wj->ctl_keep[j].sel;
            wj->ctl_keep[j].type = -1;                // used
            if (focus == j) web_focus = k;
            from = j + 1;
            break;
        }
    }
    if (focus == -2) web_focus = -2;
    web_img_next = 0;
}

// after scripts ran: show what they changed, go where they asked
static void web_js_after(void) {
    if (!web_js_on) return;
    JsVal l = js_get(js_global(), "location");   // window.location = "..." replaced the object
    if (!js_same(l, web_locv)) { char h[256]; js_cstr(l, h, sizeof h); web_resolve(h, web_js_nav); js_set(js_global(), "location", web_locv); }
    if (web_js_dirty) web_rerender();
    struct Win* w = web_win();
    if (!w) return;
    web_clamp(w);
    inv_win(w);
    if (web_js_nav[0]) {
        char u[256];
        strcpy(u, web_js_nav); web_js_nav[0] = 0;
        if (!memcmp(u, "javascript:", 11)) return;
        web_go(w, u, 1);
    }
}

// sends an event to the element at p (-1: the document), then to the elements around it, the
// document and the window. key: a key code for key events. returns 1 if a handler cancelled the default
static int web_fire(const char* type, int p, int key) {
    if (!web_js_on) return 0;
    if (web_js_dirty) web_rerender();
    static int anc[96];
    int na = p >= 0 ? doc_ancestors(p, anc, 96) : 0;
    JsVal path = js_arr(), hv[97];
    int nh = 0;
    if (p >= 0) hv[nh++] = el_val(p);
    for (int k = na - 1; k >= 0; k--) {              // innermost first; only elements with an id can have handlers
        int x, y, z, q;
        if (doc_attr_at(anc[k], "id", &x, &y, &z, &q)) hv[nh++] = el_val(anc[k]);
    }
    for (int k = 0; k < nh; k++) js_push(path, hv[k]);
    js_push(path, web_docv);
    js_push(path, js_global());
    char kn[16] = ""; int code = 0;
    if (key) {
        static const struct { int k; const char* n; int c; } map[] = {
            { '\n', "Enter", 13 }, { '\b', "Backspace", 8 }, { 27, "Escape", 27 }, { '\t', "Tab", 9 }, { ' ', " ", 32 },
            { KEY_LEFT, "ArrowLeft", 37 }, { KEY_UP, "ArrowUp", 38 }, { KEY_RIGHT, "ArrowRight", 39 }, { KEY_DOWN, "ArrowDown", 40 },
            { KEY_DEL, "Delete", 46 }, { KEY_HOME, "Home", 36 }, { KEY_END, "End", 35 }, { KEY_PGUP, "PageUp", 33 }, { KEY_PGDN, "PageDown", 34 }, { 0, 0, 0 } };
        for (int i = 0; map[i].n; i++) if (map[i].k == key) { strcpy(kn, map[i].n); code = map[i].c; }
        if (!kn[0] && key >= 33 && key < 127) { kn[0] = (char)key; kn[1] = 0; code = key >= 'a' && key <= 'z' ? key - 32 : key; }
    }
    JsVal args[4] = { js_str(type, -1), path, key ? js_str(kn, -1) : js_undef(), js_int(code) };
    int err = 0;
    JsVal r = js_call_fn(js_get(js_global(), "__fire"), js_undef(), args, 4, &err);
    if (err) web_js_err();
    web_js_after();
    return !err && js_truthy(r);
}

// runs the page's scripts in order; one with src="" is fetched first (web_poll comes back here)
static void web_js_run(void) {
    while (web_js_on) {
        if (web_js_dirty) web_rerender();
        if (!web_nscr) {
            if (!web_js_loaded) {                     // all ran: the page has loaded
                web_js_loaded = 1;
                if (!memcmp(web_status, "loading script", 14)) strcpy(web_status, "done");
                web_js_wpos = -1;
                web_fire("DOMContentLoaded", -1, 0);
                int b = doc_find_tag("body"), x, y, z, q;
                web_fire("load", b >= 0 && doc_attr_at(b, "onload", &x, &y, &z, &q) ? b : -1, 0);
            }
            break;
        }
        int tag = wj->scr[0].tag, a = wj->scr[0].a, b = wj->scr[0].b, src = wj->scr[0].src;
        web_doc[tag + 1] = 'x';                       // <script> -> <xcript>: done (same length, nothing moves)
        web_js_wpos = wj->scr[0].end;
        web_nscr--;
        memmove(&wj->scr[0], &wj->scr[1], (uint32_t)web_nscr * sizeof wj->scr[0]);
        if (src >= 0) {
            char* url = web_img_url;                  // not a local: the fetch reads it after we return
            web_resolve(web_hrefs + src, url);
            if (url[0] && net_fetch_start(url, web_page, web_page_cap)) {
                web_loading = 3;
                int n = 0; web_status[0] = 0; sb_str(web_status, &n, "loading script "); sb_str(web_status, &n, url);
                return;                               // web_poll runs it when it arrives, then comes back
            }
            char m[300]; int n = 0; m[0] = 0; sb_str(m, &n, "couldn't load script "); sb_str(m, &n, web_hrefs + src);
            web_log(m, n);
            continue;
        }
        JsVal r;
        if (js_eval(web_doc + a, b - a, &r)) web_js_err();
        if (!js_alive()) web_js_on = 0;
    }
    web_js_after();
}

// the page arrived (in web_page): keep its html in web_doc and start its scripts
static void web_js_start(int len) {
    web_js_on = web_js_loaded = 0;
    web_js_wpos = -1; web_nel = 0; web_js_ids = 0; web_js_nav[0] = 0;
    if (wj) memset(wj->timers, 0, sizeof wj->timers);
    if (!web_jsmem || len + 65536 > web_doc_cap) { web_html(web_page, len); return; }   // too big for scripts: just the text
    memcpy(web_doc, web_page, (uint32_t)len);
    web_doc_len = len; web_doc[len] = 0;
    web_nimgs = web_nctls = web_pool_used = 0; web_focus = -1;   // nothing of the last page carries over
    js_reset(web_jsmem, web_jsmem_size, pit_ticks * 2654435761u + 1);
    web_js_on = js_alive() && web_js_globals();
    if (!web_js_on) { web_html(web_page, len); return; }
    web_rerender();
    if (web_nscr || web_nspans) {
        int n = 0; char m[300]; m[0] = 0; sb_str(m, &n, "-- "); sb_str(m, &n, web_cur);
        web_log(m, n);
    }
    web_js_run();
}

// about:console: what the page's scripts logged
static void web_show_console(void) {
    web_js_on = 0;
    int n = 0;
    const char* head = "<title>console</title><h2>script console</h2><pre>";
    while (head[n]) { web_page[n] = head[n]; n++; }
    for (int i = 0; i < web_log_len && n < web_page_cap - 64; i++) {
        char c = wj->log[i];
        if (c == '<') { memcpy(web_page + n, "&lt;", 4); n += 4; }
        else if (c == '&') { memcpy(web_page + n, "&amp;", 5); n += 5; }
        else web_page[n++] = c;
    }
    if (!web_log_len) { memcpy(web_page + n, "(nothing logged yet)", 20); n += 20; }
    memcpy(web_page + n, "</pre>", 6); n += 6;
    web_html(web_page, n);
    strcpy(web_cur, "about:console"); web_set_addr(web_cur); web_scroll = 0;
    strcpy(web_status, "console");
}

// a javascript: link
static void web_js_url(const char* code) {
    if (!web_js_on) { strcpy(web_status, "scripts are off on this page"); return; }
    char* b = wj->scratch;
    int n = 0;
    for (; *code && n < 60000; code++) {
        if (*code == '%' && code[1] && code[2]) {
            int h = lc(code[1]), l = lc(code[2]);
            int hv = h >= '0' && h <= '9' ? h - '0' : h >= 'a' && h <= 'f' ? h - 87 : -1, lv = l >= '0' && l <= '9' ? l - '0' : l >= 'a' && l <= 'f' ? l - 87 : -1;
            if (hv >= 0 && lv >= 0) { b[n++] = (char)(hv * 16 + lv); code += 2; continue; }
        }
        b[n++] = *code;
    }
    JsVal r;
    if (js_eval(b, n, &r)) web_js_err();
    web_js_after();
}
// a form is about to be sent: its onsubmit can stop it
static void web_js_submit(struct Win* w, int f, int btn) {
    if (web_js_on && f >= 0) {
        int gen = web_render_gen;
        if (web_fire("submit", web_forms[f].src, 0) || web_loading == 1 || !web_js_on || f >= web_nforms) return;
        if (gen != web_render_gen) btn = -1;          // the page changed: the pressed button may have moved
    }
    web_submit(w, f, btn);
}

static int web_typable(int k) { int t = web_ctls[k].type; return t == f_text || t == f_pass || t == f_area; }

static void web_press(struct Win* w) {
    int ox = cl_x(w), oy = cl_y(w), cw = cl_w(w), ch = cl_h(w);
    int rows = web_view_rows(w);
    for (int b = 0; b < 5; b++) if (in_rect(mx, my, ox + 4 + 28 * b, oy + 4, 24, 22)) { web_button(w, b); return; }
    if (in_rect(mx, my, ox + web_ax, oy + 4, cw - web_ax - 6, 22)) { web_sel = 1; web_focus = -1; web_finding = 0; inv_win(w); return; }
    int py = oy + web_bar_h, ph = ch - web_bar_h - web_status_h;
    if (in_rect(mx, my, ox + cw - web_sb_w, py, web_sb_w, ph)) {   // scroll bar: above / below the middle pages
        web_page_by(w, my < py + ph / 2 ? -(rows - 2) : rows - 2);
        return;
    }
    if (web_js_on) { web_focus = -2; inv_win(w); }   // the page has the keyboard: its scripts see the keys
    int r = (my - py - 4) / 16;
    if (my < py + 4 || r >= web_rows || mx < web_row_x[r]) return;
    int c = (mx - web_row_x[r]) / web_row_cw[r];
    if (c >= web_row_len[r]) return;
    int o = web_row_off[r] + (web_text[web_row_off[r]] == '\1' ? 0 : c);   // an image is one character
    int tgt = -1;                                     // the innermost element with an id under the click
    if (web_js_on) for (int i = web_nspans - 1; i >= 0; i--) if (wj->spans[i].a <= o && o < wj->spans[i].b) { tgt = wj->spans[i].tag; break; }
    if (web_text[o] == '\2') {                        // a form control
        int k = 0;
        while (k < web_nctls && web_ctls[k].b <= o) k++;
        if (k >= web_nctls) return;
        int t = web_ctls[k].type;
        if (web_typable(k)) web_focus = k;
        else if (t == f_check) web_ctls[k].checked ^= 1;
        else if (t == f_radio) {
            for (int j = 0; j < web_nctls; j++)
                if (web_ctls[j].type == f_radio && web_ctls[j].form == web_ctls[k].form && !strcmp(web_hrefs + web_ctls[j].name, web_hrefs + web_ctls[k].name)) web_ctls[j].checked = 0;
            web_ctls[k].checked = 1;
        } else if (t == f_select && web_ctls[k].nopt) web_ctls[k].sel = (web_ctls[k].sel + 1) % web_ctls[k].nopt;
        inv_win(w);
        if (web_js_on) {
            int gen = web_render_gen, src = web_ctls[k].src, form = web_ctls[k].form;
            int no = web_fire("click", src, 0);
            if (gen != web_render_gen) return;        // shortcut: a click handler that changed the page skips the default
            if (no && t == f_check) web_ctls[k].checked ^= 1;
            else if (!no && (t == f_check || t == f_radio || t == f_select)) { web_fire("input", src, 0); web_fire("change", src, 0); }
            else if (!no && t == f_submit) web_js_submit(w, form, k);
            return;
        }
        if (t == f_submit) web_submit(w, web_ctls[k].form, k);
        return;
    }
    for (int i = 0; i < web_nlinks; i++) {
        if (o < web_links[i].a || o >= web_links[i].b) continue;
        const char* href = web_hrefs + web_links[i].h;
        char to[256];
        if (web_js_on && web_fire("click", tgt, 0)) return;
        if (!memcmp(href, "javascript:", 11)) { web_js_url(href + 11); return; }
        if (href[0] == '#') return;
        web_resolve(href, to);
        if (to[0]) web_go(w, to, 1);
        else { strcpy(web_status, "that kind of link can't be opened here"); inv_win(w); }
        return;
    }
    if (web_js_on) web_fire("click", tgt, 0);
}

static void web_find_from(struct Win* w, int from) {  // the next match at or after from, around the end; scrolls to it
    int l = (int)strlen(web_find);
    web_find_len = 0;
    if (!l || !web_tlen) return;
    for (int i = 0; i < web_tlen; i++) {
        int p = (from + i) % web_tlen, k = 0, line = 0;
        while (k < l && p + k < web_tlen && lc(web_text[p + k]) == lc(web_find[k])) k++;
        if (k < l) continue;
        web_find_at = p; web_find_len = l;
        web_layout(w);
        while (line + 1 < web_nlines && web_lines[line + 1] <= p) line++;
        int rows = web_view_rows(w);
        if (line < web_scroll || line >= web_scroll + rows) web_scroll = line - rows / 3;
        web_clamp(w);
        return;
    }
}

static void web_key(struct Win* w, int k) {
    int rows = web_view_rows(w);
    if (k == wk_ctrl('f')) { web_finding = 1; web_find[0] = 0; web_find_len = 0; return; }
    if (k == wk_ctrl('l')) { web_sel = 1; web_focus = -1; web_finding = 0; return; }
    if (k == wk_ctrl('r')) { web_button(w, 2); return; }
    if (k == wk_ctrl('d')) { web_button(w, 4); return; }
    if (web_finding && (k == '\n' || k == 27 || k == '\b' || (k >= 32 && k < 127))) {
        int l = (int)strlen(web_find);
        if (k == 27) { web_finding = web_find_len = 0; return; }
        if (k == '\n') { web_find_from(w, web_find_at + 1); return; }
        if (k == '\b') { if (l) web_find[l - 1] = 0; }
        else if (l < 62) { web_find[l] = (char)k; web_find[l + 1] = 0; }
        web_find_from(w, web_find_len ? web_find_at : web_scroll < web_nlines ? web_lines[web_scroll] : 0);   // from what is on screen
        return;
    }
    if (web_js_on && web_focus != -1 && web_fire("keydown", web_focus >= 0 ? web_ctls[web_focus].src : -1, k)) return;   // scripts see the key first
    if (web_focus >= web_nctls) web_focus = -2;       // a script's change took the field away
    if (k == '\t') {                                  // tab: next text field (after the last: the address bar)
        int j = web_focus < 0 ? 0 : web_focus + 1;
        while (j < web_nctls && !web_typable(j)) j++;
        web_focus = j < web_nctls ? j : -1;
        return;
    }
    if (web_focus >= 0) {                             // typing into a form field
        char* v = web_fval[web_focus];
        int n = (int)strlen(v);
        if (k == '\n') { web_js_submit(w, web_ctls[web_focus].form, -1); return; }
        if (k == 27) { web_focus = web_js_on ? -2 : -1; return; }
        if (k == '\b') { if (n) v[n - 1] = 0; if (web_js_on) web_fire("input", web_ctls[web_focus].src, 0); return; }
        if (k >= 32 && k < 127) { if (n < web_fval_len - 1) { v[n] = (char)k; v[n + 1] = 0; } if (web_js_on) web_fire("input", web_ctls[web_focus].src, 0); return; }
    }
    if (web_focus == -2 && (k == '\n' || k == 27 || k == '\b' || (k >= 32 && k < 127))) return;   // the page has the keyboard, not the bar
    if (k == '\n') { char to[256]; web_addr[web_alen] = 0; web_from_input(web_addr, to); web_go(w, to, 1); return; }
    if (k == 27) { web_set_addr(web_cur); return; }
    if (k == '\b') { if (web_sel) web_alen = 0; else if (web_alen) web_alen--; web_addr[web_alen] = 0; web_sel = 0; return; }
    if (k >= 32 && k < 127) {
        if (web_sel) web_alen = 0;
        web_sel = 0;
        if (web_alen < 250) { web_addr[web_alen++] = (char)k; web_addr[web_alen] = 0; }
        return;
    }
    if (k == KEY_UP) web_page_by(w, -3);
    else if (k == KEY_DOWN) web_page_by(w, 3);
    else if (k == KEY_PGUP) web_page_by(w, -(rows - 2));
    else if (k == KEY_PGDN) web_page_by(w, rows - 2);
    else if (k == KEY_HOME) web_page_by(w, -web_scroll);
    else if (k == KEY_END) web_page_by(w, web_total(w));
}

// ---------------------------------------------------------------- games: snake and mines
// one of each, so their state is global. snake steps on a timer (games_poll, from the main loop) while
// its window has the focus; mines needs no timer (tick() redraws the focused window, which updates the clock).
// shortcut: best scores last until logout, they aren't saved
static uint32_t game_rand(void) {
    static uint32_t s;
    uint32_t lo, hi;
    __asm__ volatile("rdtsc" : "=a"(lo), "=d"(hi));
    s = s * 1103515245u + 12345u + lo;
    return s >> 8;
}

static int game_slot(int type) {
    for (int i = 0; i < win_max; i++) if (wins[i].used && wins[i].type == type) return i;
    return -1;
}

static void game_status(const struct Win* w, const char* s) {
    int y = cl_y(w) + cl_h(w) - 22;
    gfx_fill(cl_x(w), y, cl_w(w), 22, col_face);
    gfx_hline(cl_x(w), y, cl_w(w), col_lo);
    gfx_text(cl_x(w) + 8, y + 3, s, col_black, gfx_none);
}

// ---- snake: arrows steer, eat the red food, don't hit the walls or yourself
enum { sn_max = sn_w * sn_h };
static int8_t sn_x[sn_max], sn_y[sn_max];
static int sn_len, sn_dir, sn_turn, sn_fx, sn_fy, sn_dead, sn_paused, sn_score, sn_best;
static uint32_t sn_next;
static const int sn_dx[4] = { 1, 0, -1, 0 }, sn_dy[4] = { 0, 1, 0, -1 };   // right, down, left, up

static int sn_on_snake(int x, int y) {
    for (int i = 0; i < sn_len; i++) if (sn_x[i] == x && sn_y[i] == y) return 1;
    return 0;
}
static void sn_food(void) {
    do { sn_fx = (int)(game_rand() % sn_w); sn_fy = (int)(game_rand() % sn_h); } while (sn_on_snake(sn_fx, sn_fy));
}
static void sn_reset(void) {
    sn_len = 4; sn_dir = sn_turn = 0; sn_dead = sn_paused = sn_score = 0;
    for (int i = 0; i < sn_len; i++) { sn_x[i] = (int8_t)(8 - i); sn_y[i] = sn_h / 2; }   // [0] is the head
    sn_food();
    sn_next = pit_ticks + PIT_HZ / 2;
}
static void sn_step(void) {
    sn_dir = sn_turn;
    int nx = sn_x[0] + sn_dx[sn_dir], ny = sn_y[0] + sn_dy[sn_dir];
    int grow = nx == sn_fx && ny == sn_fy;
    if (nx < 0 || ny < 0 || nx >= sn_w || ny >= sn_h) { sn_dead = 1; return; }
    for (int i = 0; i < sn_len - (grow ? 0 : 1); i++) if (sn_x[i] == nx && sn_y[i] == ny) { sn_dead = 1; return; }
    if (grow && sn_len < sn_max) sn_len++;
    for (int i = sn_len - 1; i > 0; i--) { sn_x[i] = sn_x[i - 1]; sn_y[i] = sn_y[i - 1]; }
    sn_x[0] = (int8_t)nx; sn_y[0] = (int8_t)ny;
    if (grow) {
        sn_score += 10;
        if (sn_score > sn_best) sn_best = sn_score;
        if (sn_len < sn_max) sn_food();
    }
}
static int sn_cell(const struct Win* w) {
    int c = cl_w(w) / sn_w, c2 = (cl_h(w) - 22) / sn_h;
    c = c < c2 ? c : c2;
    return c < 4 ? 4 : c;
}
static void draw_snake(struct Win* w) {
    int c = sn_cell(w), bw = c * sn_w, bh = c * sn_h;
    int bx = cl_x(w) + (cl_w(w) - bw) / 2, by = cl_y(w) + (cl_h(w) - 22 - bh) / 2;
    gfx_fill(cl_x(w), cl_y(w), cl_w(w), cl_h(w) - 22, 0x1E2A1E);
    gfx_fill(bx, by, bw, bh, 0x274227);
    gfx_frame(bx - 1, by - 1, bw + 2, bh + 2, 0x6FAF6F);
    gfx_fill(bx + sn_fx * c + 2, by + sn_fy * c + 2, c - 4, c - 4, 0xE04040);
    for (int i = sn_len - 1; i >= 0; i--)
        gfx_fill(bx + sn_x[i] * c + 1, by + sn_y[i] * c + 1, c - 2, c - 2, i ? 0x7CD47C : 0xC8FFB0);
    char s[96]; int n = 0; s[0] = 0;
    sb_str(s, &n, "score "); sb_num(s, &n, (uint32_t)sn_score);
    sb_str(s, &n, "   best "); sb_num(s, &n, (uint32_t)sn_best);
    sb_str(s, &n, sn_dead ? "   game over - enter plays again" : sn_paused ? "   paused - p goes on" : "   arrows steer, p pauses");
    game_status(w, s);
}
static void snake_key(int k) {
    int d = k == KEY_RIGHT ? 0 : k == KEY_DOWN ? 1 : k == KEY_LEFT ? 2 : k == KEY_UP ? 3 : -1;
    if (d >= 0 && !sn_dead && (d + 2) % 4 != sn_dir) sn_turn = d;   // no turning straight back
    if (k == 'p' || k == 'P') sn_paused = !sn_paused;
    if ((k == '\n' || k == ' ') && sn_dead) sn_reset();
}

// ---- mines: open every square without a mine. numbers count the mines around a square;
// right-click marks a square you think hides one. the first click is never a mine.
enum { mn_mines = 40 };
static uint8_t mn_mine[mn_n][mn_n], mn_open[mn_n][mn_n], mn_flag[mn_n][mn_n];
static int mn_state, mn_placed, mn_opened, mn_flags, mn_best;   // state: 0 playing, 1 lost, 2 won
static uint32_t mn_start, mn_end;

static void mn_reset(void) {
    for (int y = 0; y < mn_n; y++) for (int x = 0; x < mn_n; x++) mn_mine[y][x] = mn_open[y][x] = mn_flag[y][x] = 0;
    mn_state = mn_placed = mn_opened = mn_flags = 0;
}
static int mn_count(int x, int y) {
    int c = 0;
    for (int dy = -1; dy <= 1; dy++) for (int dx = -1; dx <= 1; dx++) {
        int ax = x + dx, ay = y + dy;
        if (ax >= 0 && ay >= 0 && ax < mn_n && ay < mn_n) c += mn_mine[ay][ax];
    }
    return c;
}
static void mn_place(int sx, int sy) {               // after the first click: never on or next to it
    for (int k = 0; k < mn_mines;) {
        int x = (int)(game_rand() % mn_n), y = (int)(game_rand() % mn_n);
        if (mn_mine[y][x] || (x >= sx - 1 && x <= sx + 1 && y >= sy - 1 && y <= sy + 1)) continue;
        mn_mine[y][x] = 1; k++;
    }
    mn_placed = 1; mn_start = pit_ticks;
}
static void mn_reveal(int x0, int y0) {               // opens a square; empty ones open their neighbours too
    static uint8_t stack[mn_n * mn_n][2];
    int sp = 0;
    stack[sp][0] = (uint8_t)x0; stack[sp++][1] = (uint8_t)y0;
    while (sp) {
        sp--;
        int x = stack[sp][0], y = stack[sp][1];
        if (mn_open[y][x] || mn_flag[y][x]) continue;
        mn_open[y][x] = 1; mn_opened++;
        if (mn_count(x, y)) continue;
        for (int dy = -1; dy <= 1; dy++) for (int dx = -1; dx <= 1; dx++) {
            int ax = x + dx, ay = y + dy;
            if (ax >= 0 && ay >= 0 && ax < mn_n && ay < mn_n && !mn_open[ay][ax] && sp < mn_n * mn_n) { stack[sp][0] = (uint8_t)ax; stack[sp++][1] = (uint8_t)ay; }
        }
    }
}
static int mn_origin(const struct Win* w, int* bx, int* by) {
    int s = mn_cell * mn_n;
    *bx = cl_x(w) + (cl_w(w) - s) / 2; *by = cl_y(w) + (cl_h(w) - 22 - s) / 2;
    return s;
}
static int mn_secs(void) { return mn_placed ? (int)(((mn_state ? mn_end : pit_ticks) - mn_start) / PIT_HZ) : 0; }

static void draw_mines(struct Win* w) {
    static const uint32_t num_col[9] = { 0, 0x1F4FD0, 0x1E8A2E, 0xD03030, 0x1A237E, 0x8B1A1A, 0x00838F, 0x000000, 0x606060 };
    int bx, by, s = mn_origin(w, &bx, &by);
    gfx_fill(cl_x(w), cl_y(w), cl_w(w), cl_h(w) - 22, col_face);
    gfx_frame(bx - 1, by - 1, s + 2, s + 2, col_lo);
    for (int y = 0; y < mn_n; y++)
        for (int x = 0; x < mn_n; x++) {
            int px = bx + x * mn_cell, py = by + y * mn_cell;
            int show_mine = mn_mine[y][x] && (mn_open[y][x] || mn_state == 1);
            if (mn_open[y][x] || show_mine) {
                gfx_fill(px, py, mn_cell, mn_cell, mn_open[y][x] && mn_mine[y][x] ? 0xF06060 : 0xE4E6E8);
                gfx_frame(px, py, mn_cell, mn_cell, 0xB8BCC0);
                if (show_mine) {
                    gfx_fill(px + 6, py + 6, mn_cell - 12, mn_cell - 12, col_black);
                    gfx_fill(px + mn_cell / 2 - 1, py + 3, 2, mn_cell - 6, col_black);
                    gfx_fill(px + 3, py + mn_cell / 2 - 1, mn_cell - 6, 2, col_black);
                } else {
                    int c = mn_count(x, y);
                    if (c) { char t[2] = { (char)('0' + c), 0 }; gfx_text(px + 7, py + 3, t, num_col[c], gfx_none); gfx_text(px + 8, py + 3, t, num_col[c], gfx_none); }
                }
            } else {
                gfx_fill(px, py, mn_cell, mn_cell, 0xC6CACE);
                gfx_bevel(px, py, mn_cell, mn_cell, col_hi, col_lo);
                if (mn_flag[y][x]) {                  // a little red flag on a pole
                    gfx_fill(px + 10, py + 5, 2, 12, col_black);
                    for (int r = 0; r < 5; r++) gfx_hline(px + 12 - (5 - r), py + 5 + r, 5 - r, 0xD02020);
                    gfx_hline(px + 7, py + 16, 8, col_black);
                }
            }
        }
    char t[96]; int n = 0; t[0] = 0;
    sb_str(t, &n, "mines "); sb_num(t, &n, (uint32_t)(mn_mines - mn_flags > 0 ? mn_mines - mn_flags : 0));
    sb_str(t, &n, "   time "); sb_num(t, &n, (uint32_t)mn_secs());
    if (mn_best) { sb_str(t, &n, "   best "); sb_num(t, &n, (uint32_t)mn_best); }
    sb_str(t, &n, mn_state == 1 ? "   boom! enter: new game" : mn_state == 2 ? "   cleared! enter: new game" : "   right-click marks");
    game_status(w, t);
}
static int mn_cell_at(const struct Win* w, int* x, int* y) {
    int bx, by, s = mn_origin(w, &bx, &by);
    if (!in_rect(mx, my, bx, by, s, s)) return 0;
    *x = (mx - bx) / mn_cell; *y = (my - by) / mn_cell;
    return 1;
}
static void mines_press(struct Win* w) {
    int x, y;
    if (mn_state || !mn_cell_at(w, &x, &y) || mn_flag[y][x] || mn_open[y][x]) return;
    if (!mn_placed) mn_place(x, y);
    if (mn_mine[y][x]) { mn_open[y][x] = 1; mn_state = 1; mn_end = pit_ticks; inv_win(w); return; }
    mn_reveal(x, y);
    if (mn_opened == mn_n * mn_n - mn_mines) {
        mn_state = 2; mn_end = pit_ticks;
        if (!mn_best || mn_secs() < mn_best) mn_best = mn_secs();
    }
    inv_win(w);
}
static void mines_flag(struct Win* w) {
    int x, y;
    if (mn_state || !mn_cell_at(w, &x, &y) || mn_open[y][x]) return;
    mn_flag[y][x] ^= 1;
    mn_flags += mn_flag[y][x] ? 1 : -1;
    inv_win(w);
}
static void mines_key(int k) { if (k == '\n' || k == ' ' || k == 'n' || k == 'N') mn_reset(); }

// the main loop calls this every round: moves the snake while its window has the focus
static void games_poll(void) {
    int s = game_slot(win_snake);
    if (s < 0 || s != wm_focus() || sn_dead || sn_paused || (int)(pit_ticks - sn_next) < 0) return;
    sn_step();
    int period = PIT_HZ / 8 - sn_len / 6;             // a little faster as it grows
    sn_next = pit_ticks + (uint32_t)(period < PIT_HZ / 25 ? PIT_HZ / 25 : period);
    inv(cl_x(&wins[s]), cl_y(&wins[s]), cl_w(&wins[s]), cl_h(&wins[s]));
}

// ---------------------------------------------------------------- mouse: actions
static void wm_menu_action(int i) {
    if (i >= k_apps_at && i < k_apps_at + ma_n) {     // an installed app: run it in a new terminal
        term_launch(ma_exec[i - k_apps_at]);
        inv_all();
        return;
    }
    if (i >= k_apps_at) i -= ma_n;
    switch (i) {
        case 0: wm_new(win_term); break;
        case 1: wm_new(win_files); break;
        case 2: wm_new(win_info); break;
        case 3: wm_new(win_note); break;
        case 4: wm_new(win_web); break;
        case 5: wm_new(win_snake); break;
        case 6: wm_new(win_mines); break;
        case 7: wm_new(win_photos); break;
        case 8: wm_new(win_calc); break;
        case 9: wm_new(win_tasks); break;
        case 10: wm_new(win_pkgs); break;
        case 11: wm_new(win_hex); break;
        case 12: wm_new(win_ide); break;
        case 14: wm_cycle(); break;
        case 15: wm_tile(); break;
        case 17: wm_quit = 1; break;
        default: break;
    }
    inv_all();
}

static int is_double(int kind, int id) {
    uint32_t now = pit_ticks;
    int dbl = (last_click_kind == kind && last_click_id == id && now - last_click_tick < 40);
    last_click_tick = now;
    last_click_kind = dbl ? 0 : kind;      // a double click is used up
    last_click_id = id;
    return dbl;
}

static void focus_window(int slot) {
    int prev = wm_focus();
    wm_raise(slot);
    wins[slot].minimized = 0;
    inv_win(&wins[slot]);
    if (prev >= 0) inv_win(&wins[prev]);
    inv(0, 0, gfx_w, taskbar_h);
}

static void show_desktop(void) {                      // hide every window here, or bring them all back
    int any = 0;
    for (int i = 0; i < win_max; i++) if (wins[i].used && wins[i].desk == wm_cur && !wins[i].minimized) any = 1;
    for (int i = 0; i < win_max; i++) if (wins[i].used && wins[i].desk == wm_cur) wins[i].minimized = any;
    inv_all();
}

static void panel_click(void) {                       // the dock
    int i = dock_at(mx, my);
    if (i == 0) show_desktop();
    else if (i > 0) wm_new(dock_type[i]);
}

static void taskbar_click(void) {                     // the top panel
    if (mx < apps_w) { wm_menu = !wm_menu; wm_menu_sel = -1; menu_apps_load(); inv_all(); return; }
    for (int d = 0; d < win_desks; d++) {
        int px, py;
        pager_pos(d, &px, &py);
        if (in_rect(mx, my, px, py, pg_w, pg_h)) { desk_switch(d); return; }
    }
    int n = tb_count();
    if (n == 0 || mx < tb_x0()) return;
    int bw = tb_bw(n), k = (mx - tb_x0()) / bw;
    for (int i = 0; i < win_max; i++) {
        if (!wins[i].used || wins[i].desk != wm_cur) continue;
        if (k-- != 0) continue;
        if (wins[i].minimized) focus_window(i);
        else if (i == wm_focus()) { wins[i].minimized = 1; inv_all(); }
        else focus_window(i);
        return;
    }
}

// ---------------------------------------------------------------- file manager: input
// left click inside a file manager's client area
static void files_press(struct Win* w) {
    fm_validate(w);
    fm_collect(w->dir);
    struct fm_geo g;
    fm_layout(w, &g);

    for (int i = 0; i < fm_btns; i++) {
        int bx, by, bw;
        fm_btn_rect(&g, i, &bx, &by, &bw);
        if (in_rect(mx, my, bx, by, bw, 24)) {
            if (fm_btn_enabled(w, i)) fm_do_button(w, i);
            inv_win(w);
            return;
        }
    }
    w->msg[0] = '\0';

    if (g.tree_w && in_rect(mx, my, g.ox, g.body_y, g.tree_w - 4, g.body_h)) {
        fm_tree_n = 0;
        fm_tree_add(root_dir, 0);
        int row = (my - (g.body_y + 2)) / fm_tree_row;
        if (row >= 0 && row < fm_tree_n) fm_goto(w, fm_tree[row]);
        inv_win(w);
        return;
    }

    if (in_rect(mx, my, g.view_x + g.view_w, g.view_y, fm_sb_w, g.view_h)) {       // scrollbar
        if (g.max_scroll > 0) {
            int ty, th;
            fm_thumb(&g, w->scroll, &ty, &th);
            if (my >= ty && my < ty + th) { drag = 3; drag_slot = (int)(w - wins); drag_dy = my - ty; }
            else w->scroll += (my < ty ? -g.view_h : g.view_h);
        }
        inv_win(w);
        return;
    }

    int idx = fm_item_at(w, &g, mx, my);
    if (idx >= 0) {
        struct FSNode* it = fm_items[idx];
        fm_select(w, it);
        if (is_double(3, idx)) fm_open_item(w, it);
    } else if (in_rect(mx, my, g.view_x, g.view_y, g.view_w, g.view_h)) {
        w->sel = (void*)0;
    }
    inv_win(w);
}

// the scrollbar thumb is being dragged
static void files_drag(struct Win* w) {
    fm_validate(w);
    fm_collect(w->dir);
    struct fm_geo g;
    fm_layout(w, &g);
    if (g.max_scroll <= 0) return;
    int ty, th;
    fm_thumb(&g, w->scroll, &ty, &th);
    int range = g.view_h - th;
    if (range <= 0) return;
    int pos = my - drag_dy - g.view_y;
    if (pos < 0) pos = 0;
    if (pos > range) pos = range;
    int ns = pos * g.max_scroll / range;
    if (ns != w->scroll) { w->scroll = ns; inv_win(w); }
}

static void files_key(struct Win* w, int k) {
    fm_validate(w);
    fm_collect(w->dir);
    struct fm_geo g;
    fm_layout(w, &g);

    if (w->prompt) {                                       // typing a name, or confirming a delete
        if (k == 27) { w->prompt = pm_none; w->msg[0] = '\0'; return; }
        if (k == '\n') { fm_commit(w); return; }
        if (w->prompt == pm_delete) return;
        if (k == '\b') { if (w->plen > 0) w->pbuf[--w->plen] = '\0'; return; }
        if (k > 32 && k < 127 && w->plen < 31) {
            w->pbuf[w->plen++] = (char)k;
            w->pbuf[w->plen] = '\0';
        }
        return;
    }

    int idx = fm_sel_index(w);
    int page = (g.view_h / g.row_h > 0 ? g.view_h / g.row_h : 1) * g.cols;
    int ni = idx;
    w->msg[0] = '\0';
    switch (k) {
        case KEY_LEFT:  ni = idx < 0 ? 0 : idx - 1; break;
        case KEY_RIGHT: ni = idx < 0 ? 0 : idx + 1; break;
        case KEY_UP:    ni = idx < 0 ? 0 : idx - g.cols; break;
        case KEY_DOWN:  ni = idx < 0 ? 0 : idx + g.cols; break;
        case KEY_PGUP:  ni = idx < 0 ? 0 : idx - page; break;
        case KEY_PGDN:  ni = idx < 0 ? 0 : idx + page; break;
        case KEY_HOME:  ni = 0; break;
        case KEY_END:   ni = fm_items_n - 1; break;
        case '\n':      if (idx >= 0) fm_open_item(w, fm_items[idx]); return;
        case '\b':      fm_do_button(w, 0); return;
        case KEY_DEL:   fm_do_button(w, 5); return;
        default: return;
    }
    if (fm_items_n == 0) return;
    if (ni < 0) ni = 0;
    if (ni >= fm_items_n) ni = fm_items_n - 1;
    fm_select(w, fm_items[ni]);
    fm_ensure_visible(w, &g, ni);
}

static void window_press(int slot) {
    struct Win* w = &wins[slot];
    if (slot != wm_focus()) focus_window(slot);
    int edges;
    int hit = win_hit(w, mx, my, &edges);

    if (hit == hit_close) { wm_close(slot); return; }
    if (hit == hit_max)   { wm_toggle_max(w); return; }
    if (hit == hit_min)   { w->minimized = 1; inv_all(); return; }
    if (hit == hit_title) {
        if (is_double(1, slot)) { wm_toggle_max(w); return; }
        if (!w->maxed) { drag = 1; drag_slot = slot; drag_dx = mx - w->x; drag_dy = my - w->y; }
        return;
    }
    if (hit == hit_resize) {
        drag = 2; drag_slot = slot; drag_edges = edges;
        drag_ox = w->x; drag_oy = w->y; drag_ow = w->w; drag_oh = w->h;
        drag_mx = mx; drag_my = my;
        return;
    }
    // client area
    if (w->type == win_files) {
        files_press(w);
    } else if (w->type == win_info) {
        int side = cl_w(w) >= 380 ? cc_side_w : 0;
        if (side) {
            for (int i = 0; i < cc_pages; i++) {
                if (in_rect(mx, my, cl_x(w) + 4, cl_y(w) + 8 + i * 28, side - 10, 24)) { w->page = i; inv_win(w); }
            }
        }
        if (w->page == 3) {                                  // display page: resolution buttons
            for (int i = 0; i < res_n; i++) {
                int bx, by;
                res_btn_pos(w, i, &bx, &by);
                if (in_rect(mx, my, bx, by, res_btn_w, res_btn_h)) { wm_set_res(res_modes[i][0], res_modes[i][1]); return; }
            }
            for (int i = 0; i < 2; i++) {                    // mouse speed - / +
                int bx, by;
                spd_btn_pos(w, i, &bx, &by);
                if (!in_rect(mx, my, bx, by, 24, 20)) continue;
                mouse_speed += i ? 1 : -1;
                if (mouse_speed < 1) mouse_speed = 1;
                if (mouse_speed > 10) mouse_speed = 10;
                wm_conf_save();
                inv_win(w);
            }
        }
    } else if (w->type == win_web) {
        web_press(w);
    } else if (w->type == win_mines) {
        mines_press(w);
    } else if (w->type == win_photos) {
        photos_press(w);
    } else if (w->type == win_calc) {
        calc_press(w);
    } else if (w->type == win_tasks) {
        tasks_press(w);
    } else if (w->type == win_pkgs) {
        pkgs_press(w);
    } else if (w->type == win_hex) {
        hex_press(w);
    } else if (w->type == win_ide) {
        ide_press(w);
    } else if (w->type == win_note) {
        int sx, sy;
        note_button_rect(w, &sx, &sy);
        if (in_rect(mx, my, sx, sy, 64, 18)) { note_key(w, wk_ctrl_s); inv_win(w); }
    }
}

static void desktop_press(void) {
    int hit = -1;
    for (int i = 0; i < desk_icons; i++) {
        int x, y;
        icon_pos(i, &x, &y);
        if (in_rect(mx, my, x - 24, y, 96, 78)) hit = i;
    }
    if (hit >= 0 && is_double(2, hit)) { sel_icon = -1; wm_new(launcher_type[hit]); return; }
    if (sel_icon != hit) { sel_icon = hit; inv(0, desk_y, 280, desk_h); }
}

static void on_press(void) {
    if (extras_press()) return;                       // a popup (calendar, right-click menu) took the click
    if (wm_menu) {
        int it = menu_item_at(mx, my);
        if (it >= 0) { wm_menu = 0; wm_menu_action(it); inv_all(); return; }
        int on_k = in_rect(mx, my, 0, 0, apps_w, taskbar_h);
        wm_menu = 0;
        inv_all();
        if (on_k) return;                      // clicking k again just closes the menu
    }
    if (my >= panel_y) { panel_click(); return; }
    if (my < taskbar_h) { taskbar_click(); return; }
    int slot = win_at(mx, my);
    if (slot >= 0) { window_press(slot); return; }
    desktop_press();
}

static void snap_track(void);
static void ctx_hover(void);
static void on_motion(void) {
    ctx_hover();
    if (wm_menu) {
        int it = menu_item_at(mx, my);
        if (it != wm_menu_sel) { wm_menu_sel = it; inv(menu_x, menu_top, menu_w, menu_height()); }
    }
    if (!drag) return;
    struct Win* w = &wins[drag_slot];
    if (!w->used) { drag = 0; return; }
    if (drag == 3) { files_drag(w); return; }
    int ox = w->x, oy = w->y, ow = w->w, oh = w->h;

    if (drag == 1) {
        w->x = mx - drag_dx;
        w->y = my - drag_dy;
        snap_track();
    } else {
        int dx = mx - drag_mx, dy = my - drag_my;
        int nx = drag_ox, ny = drag_oy, nw = drag_ow, nh = drag_oh;
        if (drag_edges & edge_l) { nx = drag_ox + dx; nw = drag_ow - dx; }
        if (drag_edges & edge_r) { nw = drag_ow + dx; }
        if (drag_edges & edge_t) { ny = drag_oy + dy; nh = drag_oh - dy; }
        if (drag_edges & edge_b) { nh = drag_oh + dy; }
        if (nw < win_min_w) { if (drag_edges & edge_l) nx -= win_min_w - nw; nw = win_min_w; }
        if (nh < win_min_h) { if (drag_edges & edge_t) ny -= win_min_h - nh; nh = win_min_h; }
        if (nx < 0) { nw += nx; nx = 0; }
        if (ny < desk_y) { nh -= desk_y - ny; ny = desk_y; }
        if (nx + nw > gfx_w) nw = gfx_w - nx;
        if (ny + nh > desk_y + desk_h) nh = desk_y + desk_h - ny;
        w->x = nx; w->y = ny; w->w = nw; w->h = nh;
    }
    wm_clamp(w);
    if (w->x != ox || w->y != oy || w->w != ow || w->h != oh) {
        inv(ox, oy, ow, oh);
        inv_win(w);
    }
}

// ---------------------------------------------------------------- resolution
// switches the video mode while the desktop is running. every window is pulled back
// inside the new desktop area (maximized ones are re-maximized) and everything repaints.
static void wm_set_res(int w, int h) {
    if (w == gfx_w && h == gfx_h) return;
    if (!gfx_set_mode(w, h)) return;
    pref_w = gfx_w; pref_h = gfx_h;
    wm_conf_save();
    for (int i = 0; i < win_max; i++) {
        struct Win* win = &wins[i];
        if (!win->used) continue;
        clamp_rect(&win->sx, &win->sy, &win->sw, &win->sh);
        if (win->maxed) { win->x = 0; win->y = desk_y; win->w = gfx_w; win->h = desk_h; }
        else wm_clamp(win);
    }
    if (mx > gfx_w - 1) mx = gfx_w - 1;
    if (my > gfx_h - 1) my = gfx_h - 1;
    drag = 0;
    dirty = 0;
    inv_all();
}

// parses "1920x1080"
static int parse_res(const char* s, int* w, int* h) {
    int a = 0, b = 0, n = 0;
    while (*s >= '0' && *s <= '9') { a = a * 10 + (*s - '0'); s++; n++; if (a > 99999) return 0; }
    if (n == 0 || (*s != 'x' && *s != 'X')) return 0;
    s++;
    n = 0;
    while (*s >= '0' && *s <= '9') { b = b * 10 + (*s - '0'); s++; n++; if (b > 99999) return 0; }
    if (n == 0 || *s != '\0') return 0;
    *w = a; *h = b;
    return 1;
}

// ---------------------------------------------------------------- keyboard
static void wm_menu_key(int k) {
    if (k == 27 || k == wk_f(11)) { wm_menu = 0; return; }
    if (k == KEY_UP || k == KEY_DOWN) {
        int d = (k == KEY_DOWN) ? 1 : -1;
        int i = wm_menu_sel < 0 ? (d > 0 ? -1 : 0) : wm_menu_sel;
        do { i = (i + d + menu_n()) % menu_n(); } while (menu_label(i) == (const char*)0);
        wm_menu_sel = i;
    } else if (k == '\n' && wm_menu_sel >= 0) {
        int s = wm_menu_sel;
        wm_menu = 0;
        wm_menu_action(s);
    }
}

static void wm_handle_key(int k) {
    int f = wm_focus();

    if (k == wk_f(10)) { wm_quit = 1; return; }
    if (extras_key(k)) return;                        // alt+tab, esc on a popup
    if (wm_menu) { wm_menu_key(k); return; }

    if (wm_mode != 0) {                               // keyboard move / resize
        if (k == '\n' || k == 27 || k == wk_f(5) || k == wk_f(6)) { wm_mode = 0; return; }
        if (f < 0) { wm_mode = 0; return; }
        struct Win* w = &wins[f];
        int dx = ((k == KEY_RIGHT) - (k == KEY_LEFT)) * 8;
        int dy = ((k == KEY_DOWN) - (k == KEY_UP)) * 8;
        if (wm_mode == 1) { w->x += dx; w->y += dy; }
        else {
            w->w += dx; w->h += dy;
            if (w->w < win_min_w) w->w = win_min_w;
            if (w->h < win_min_h) w->h = win_min_h;
        }
        if (dx || dy) w->maxed = 0;
        wm_clamp(w);
        return;
    }

    if (k >= wk_cf(1) && k <= wk_cf(win_desks)) { desk_switch(k - wk_cf(1)); return; }
    if (k >= wk_sf(1) && k <= wk_sf(win_desks)) { if (f >= 0) wins[f].desk = k - wk_sf(1); return; }

    switch (k) {
        case wk_f(1): wm_cycle(); return;
        case wk_f(2): wm_new(win_term); return;
        case wk_f(3): wm_new(win_info); return;
        case wk_f(9): wm_new(win_note); return;
        case wk_f(12): wm_new(win_files); return;
        case wk_f(4): if (f >= 0) wm_close(f); return;
        case wk_f(5): if (f >= 0) wm_mode = 1; return;
        case wk_f(6): if (f >= 0) wm_mode = 2; return;
        case wk_f(7): if (f >= 0) wm_toggle_max(&wins[f]); return;
        case wk_f(8): wm_tile(); return;
        case wk_f(11): wm_menu = 1; wm_menu_sel = 0; menu_apps_load(); return;
        default: break;
    }

    if (f < 0) return;
    int t = task_of(f);
    if (t >= 0) { prog_key(t, k); return; }          // typing goes to the program
    if (wins[f].type == win_term) term_key(&wins[f], k);
    else if (wins[f].type == win_note) note_key(&wins[f], k);
    else if (wins[f].type == win_info) info_key(&wins[f], k);
    else if (wins[f].type == win_files) files_key(&wins[f], k);
    else if (wins[f].type == win_web) { web_key(&wins[f], k); inv_win(&wins[f]); }
    else if (wins[f].type == win_snake) { snake_key(k); inv_win(&wins[f]); }
    else if (wins[f].type == win_mines) { mines_key(k); inv_win(&wins[f]); }
    else if (wins[f].type == win_photos) { photos_key(&wins[f], k); inv_win(&wins[f]); }
    else if (wins[f].type == win_calc) { calc_key(k); inv_win(&wins[f]); }
    else if (wins[f].type == win_pkgs) pkgs_key(&wins[f], k);
    else if (wins[f].type == win_hex) hex_key(&wins[f], k);
    else if (wins[f].type == win_ide) ide_key(&wins[f], k);
}

// ---------------------------------------------------------------- entry point
// twice a second: blink the text cursor, refresh the clock and the control center
static void tick(void) {
    static int saves = 0;
    if (++saves >= 10) { saves = 0; kfs_save(0); }   // every ~5 s, writes only if something changed
    char old[16];
    strcpy(old, clock_top);
    clock_update();
    if (strcmp(old, clock_top) != 0) inv(0, 0, gfx_w, taskbar_h);           // the clock is in the top panel
    int f = wm_focus();
    if (f >= 0 && wins[f].type != win_info) inv(cl_x(&wins[f]), cl_y(&wins[f]), cl_w(&wins[f]), cl_h(&wins[f]));
    for (int i = 0; i < win_max; i++) {                 // live views: control center, file manager
        struct Win* w = &wins[i];
        if (w->used && (w->type == win_info || w->type == win_files || w->type == win_tasks) && w->desk == wm_cur && !w->minimized) inv_win(w);
    }
    extras_tick();
}

// ---------------------------------------------------------------- the login screen
// the wallpaper dimmed, a big clock, the cat avatar, two fields and a log in button.
static void login_field(int x, int y, int w, const char* text, int dots, const char* hint, int focused) {
    if (focused) gfx_rrect16(x * 16 - 32, y * 16 - 32, (w + 4) * 16, 44 * 16, 22 * 16, col_accent, col_accent, 256, 16);
    gfx_rrect16(x * 16, y * 16, w * 16, 40 * 16, 20 * 16, 0x1E1E1E, 0x1E1E1E, 200, 16);
    int ty = y + (40 - gfx_font_h(font_ui)) / 2, tx = x + 18;
    if (!text[0]) gfx_text_font(font_ui, tx, ty, hint, 0x8A8A8A);
    else if (dots) for (int i = 0; text[i] && i < 24; i++) gfx_rrect16((tx + i * 12) * 16, (y + 16) * 16, 128, 128, 64, 0xF0F0F0, 0xF0F0F0, 256, 16);
    else tx += gfx_text_font(font_ui, tx, ty, text, 0xF0F0F0);
    if (focused && ((pit_ticks / 50) & 1) == 0) gfx_fill(dots ? tx + (int)strlen(text) * 12 : tx + 1, y + 10, 2, 20, 0xF0F0F0);
}

// where the fields and the button are: 0 user name, 1 password, 2 log in
static void login_box(int i, int* x, int* y, int* w) {
    int ay = gfx_h * 52 / 100 - 120, fy = ay + 2 * 52 + 28;
    *w = i == 2 ? 140 : 300; *x = gfx_w / 2 - *w / 2; *y = fy + 54 * i;
}

static void login_draw(const char* name, const char* pass, int focus, const char* msg, int hover) {
    int W = gfx_w, H = gfx_h, cx = W / 2;
    gfx_clip_reset();
    if (wall_buf()) { if (wall_w != W || wall_h != H) wall_make(); gfx_blit(0, 0, W, H, wall_buf(), W); }
    else gfx_vgradient(0, 0, W, H, col_desk_top, col_desk_bot);
    gfx_blend(0, 0, W, H, 0x000000, 110);
    clock_update();
    int y = H * 12 / 100;
    gfx_text_font(font_big, cx - gfx_text_font_w(font_big, clock_top) / 2, y, clock_top, 0xFFFFFF);
    y += gfx_font_h(font_big);
    gfx_text_font(font_med, cx - gfx_text_font_w(font_med, clock_bot) / 2, y, clock_bot, 0xDDDDDD);
    int ay = H * 52 / 100 - 120, r = 52;                // the avatar: the cat on a blue disc
    gfx_rrect16((cx - r) * 16, ay * 16, 2 * r * 16, 2 * r * 16, r * 16, 0x62A0EA, 0x1A5FB4, 256, 16);
    gfx_ring16(cx * 16, (ay + r) * 16, r * 16, 2 * 16, 0xFFFFFF, 120);
    int cw = r * 3 / 2, ch = cw * cat_h / cat_w;
    gfx_mask(cx - cw / 2, ay + r - ch / 2, cw, ch, cat_mask, cat_w, cat_h, 0xFFFFFF, 256);
    int fx, fy, fw, bx, by, bw;
    login_box(0, &fx, &fy, &fw);
    login_field(fx, fy, fw, name, 0, "user name", focus == 0);
    login_field(fx, fy + 54, fw, pass, 1, "password", focus == 1);
    login_box(2, &bx, &by, &bw);
    uint32_t bc = hover ? 0x4A94F0 : col_accent;
    gfx_rrect16(bx * 16, by * 16, bw * 16, 40 * 16, 20 * 16, bc, bc, 256, 16);
    gfx_text_font(font_bold, cx - gfx_text_font_w(font_bold, "log in") / 2, by + (40 - gfx_font_h(font_bold)) / 2, "log in", 0xFFFFFF);
    if (msg[0]) gfx_text_font(font_ui, cx - gfx_text_font_w(font_ui, msg) / 2, by + 52, msg, 0xFF7B72);
    const char* hint = "tab: next field    enter: log in    esc: clear";
    gfx_text_font(font_ui, cx - gfx_text_font_w(font_ui, hint) / 2, H - 40, hint, 0xAAAAAA);
    gfx_present(0, 0, W, H);
}

int wm_login(void) {
    wm_conf_load();
    if (!gfx_open(pref_w, pref_h)) return 0;
    int mouse = input_open(), lx = gfx_w / 2, ly = gfx_h * 3 / 4, btn = 0, hover = 0, fx2 = 0, fy2 = 0;
    char name[32] = "", pass[32] = "", msg[48] = "";
    int focus = 0, done = 0, submit = 0;
    uint32_t last = 0xFFFFFFFFu;
    while (!done) {
        int k, changed = 0, moved = 0;
        struct mouse_evt e;
        while (input_mouse(&e)) {                      // the same pointer maths as the desktop
            fx2 += e.dx * mouse_speed; fy2 += e.dy * mouse_speed;
            lx += fx2 / 2; fx2 %= 2; ly += fy2 / 2; fy2 %= 2;
            if (lx < 0) lx = 0;
            if (ly < 0) ly = 0;
            if (lx > gfx_w - 1) lx = gfx_w - 1;
            if (ly > gfx_h - 1) ly = gfx_h - 1;
            int was = btn, hit = -1;
            btn = e.buttons;
            for (int i = 0; i < 3; i++) { int bx, by, bw; login_box(i, &bx, &by, &bw); if (in_rect(lx, ly, bx, by, bw, 40)) hit = i; }
            if ((hit == 2) != hover) { hover = hit == 2; changed = 1; }
            if ((btn & 1) && !(was & 1) && hit >= 0) {
                if (hit == 2) submit = 1; else focus = hit;
                changed = 1;
            }
            moved = 1;
        }
        while ((k = input_key()) != 0 && !done) {
            char* b = focus ? pass : name;
            int n = (int)strlen(b);
            changed = 1;
            if (k == '\t' || k == KEY_UP || k == KEY_DOWN) focus ^= 1;
            else if (k == 27) { name[0] = pass[0] = msg[0] = 0; focus = 0; }
            else if (k == '\b') { if (n) b[n - 1] = 0; }
            else if (k == '\n' && focus == 0) focus = 1;
            else if (k == '\n') submit = 1;
            else if (k >= 32 && k < 127 && n < 31) { b[n] = (char)k; b[n + 1] = 0; }
        }
        if (submit) {
            submit = 0;
            int idx = user_find(name);
            if (idx >= 0 && pw_check(idx, pass)) { current_user = idx; done = 1; }
            else { strcpy(msg, "wrong user name or password"); pass[0] = 0; focus = 1; }
        }
        uint32_t t = pit_ticks / 50;                   // the clock and the blinking caret
        if (t != last) { last = t; changed = 1; }
        if (changed && !done) login_draw(name, pass, focus, msg, hover);
        if ((mouse || usb_has_mouse()) && (changed || moved) && !done) gfx_cursor(lx, ly, cur_arrow);
        if (!changed && !moved && !usb_has_mouse()) __asm__ volatile("hlt");
    }
    for (int i = 0; i < 32; i++) pass[i] = 0;          // don't leave the password in memory
    input_close();
    kbd_reset_state();
    return 1;                                         // the screen stays open: cmd_wm takes it over
}

// ---------------------------------------------------------------- desktop extras
// notifications (top right, gone after 4 s), window snapping (drag to an edge), alt+tab with
// thumbnails, a calendar under the clock, a right-click menu on the desktop, the scroll wheel.

static struct { char m[64]; uint32_t until; } nt[3];
enum { nt_w = 320, nt_h = 52 };
static void notify(const char* msg) {
    nt[2] = nt[1]; nt[1] = nt[0];
    int k = 0;
    while (msg[k] && k < 63) { nt[0].m[k] = msg[k]; k++; }
    nt[0].m[k] = 0; nt[0].until = pit_ticks + 4 * PIT_HZ;
    inv(gfx_w - nt_w - 40, taskbar_h, nt_w + 40, 3 * (nt_h + 10) + 30);
}

// -- snapping: drag a window's title to the left / right edge (half the screen) or the top (maximize)
static int snap_zone;                                 // 0 none, 1 left, 2 right, 3 top
static void snap_area(int z, int* x, int* y, int* w, int* h) {
    *y = desk_y; *h = desk_h; *w = z == 3 ? gfx_w : gfx_w / 2; *x = z == 2 ? gfx_w - gfx_w / 2 : 0;
}
static void snap_track(void) {
    int z = mx <= 0 ? 1 : mx >= gfx_w - 1 ? 2 : my <= taskbar_h ? 3 : 0;
    if (z != snap_zone) { snap_zone = z; inv(0, desk_y, gfx_w, desk_h); }
}
static void snap_preview(void) {
    if (!snap_zone || drag != 1) return;
    int x, y, w, h;
    snap_area(snap_zone, &x, &y, &w, &h);
    gfx_rrect16((x + 6) * 16, (y + 6) * 16, (w - 12) * 16, (h - 12) * 16, 10 * 16, col_accent, col_accent, 70, 16);
}
static void snap_drop(void) {
    int z = snap_zone;
    snap_zone = 0;
    if (drag != 1 || !z || !wins[drag_slot].used) return;
    struct Win* w = &wins[drag_slot];
    if (z == 3) { if (!w->maxed) wm_toggle_max(w); }
    else {
        w->sx = w->x; w->sy = w->y; w->sw = w->w; w->sh = w->h;
        snap_area(z, &w->x, &w->y, &w->w, &w->h);
    }
    inv_all();
}

// -- alt+tab: hold alt, tab through this desktop's windows (most recent first), let go to switch
enum { sw_tw = 220, sw_th = 140, sw_cell_w = 240, sw_cell_h = 190 };
static int sw_on, sw_sel, sw_n, sw_list[win_max], sw_w[win_max], sw_h[win_max];
static uint32_t* sw_thumb(int i) { return (uint32_t*)fx_mem + i * sw_tw * sw_th; }
static void sw_open(void) {
    sw_n = 0;
    for (int i = wm_count - 1; i >= 0; i--)
        if (wins[wm_order[i]].used && wins[wm_order[i]].desk == wm_cur) sw_list[sw_n++] = wm_order[i];
    if (!sw_n) return;
    sw_on = 1; sw_sel = sw_n > 1 ? 1 : 0;
    uint32_t* bb = gfx_back();
    for (int i = 0; i < sw_n && fx_mem; i++) {        // each window drawn alone, then shrunk
        struct Win* w = &wins[sw_list[i]];
        int x0 = w->x < 0 ? 0 : w->x, y0 = w->y < 0 ? 0 : w->y;
        int x1 = w->x + w->w > gfx_w ? gfx_w : w->x + w->w, y1 = w->y + w->h > gfx_h ? gfx_h : w->y + w->h;
        if (x1 - x0 < 2 || y1 - y0 < 2) { sw_w[i] = 0; continue; }
        gfx_clip_reset();
        gfx_fill(x0, y0, x1 - x0, y1 - y0, 0x202020);
        gfx_clip_push(x0, y0, x1 - x0, y1 - y0);
        draw_win(w, 0);
        gfx_clip_reset();
        int rw = x1 - x0, rh = y1 - y0, tw = sw_tw, th = rh * sw_tw / rw;
        if (th > sw_th) { th = sw_th; tw = rw * sw_th / rh; }
        if (tw < 1) tw = 1;
        if (th < 1) th = 1;
        sw_w[i] = tw; sw_h[i] = th;
        uint32_t* t = sw_thumb(i);
        for (int y = 0; y < th; y++)
            for (int x = 0; x < tw; x++) {             // 2x2 samples per thumbnail pixel
                int sx = x0 + x * rw / tw, sy = y0 + y * rh / th;
                int sx2 = sx + 1 < x1 ? sx + 1 : sx, sy2 = sy + 1 < y1 ? sy + 1 : sy;
                uint32_t a = bb[sy * gfx_w + sx], b = bb[sy * gfx_w + sx2], c = bb[sy2 * gfx_w + sx], d = bb[sy2 * gfx_w + sx2];
                t[y * tw + x] = ((((a >> 16 & 255) + (b >> 16 & 255) + (c >> 16 & 255) + (d >> 16 & 255)) / 4) << 16) |
                                ((((a >> 8 & 255) + (b >> 8 & 255) + (c >> 8 & 255) + (d >> 8 & 255)) / 4) << 8) |
                                (((a & 255) + (b & 255) + (c & 255) + (d & 255)) / 4);
            }
    }
    inv_all();
}
static void sw_geo(int* x, int* y, int* cols, int* w, int* h) {
    *cols = sw_n < 5 ? sw_n : 5;
    int rows = (sw_n + *cols - 1) / *cols;
    *w = *cols * sw_cell_w + 24; *h = rows * sw_cell_h + 24;
    *x = (gfx_w - *w) / 2; *y = (gfx_h - *h) / 2;
}
static void sw_draw(void) {
    int px, py, cols, pw, ph;
    sw_geo(&px, &py, &cols, &pw, &ph);
    gfx_rrect16(px * 16, py * 16, pw * 16, ph * 16, 14 * 16, 0x262626, 0x262626, 235, 16);
    for (int i = 0; i < sw_n; i++) {
        int cx = px + 12 + (i % cols) * sw_cell_w, cy = py + 12 + (i / cols) * sw_cell_h;
        struct Win* w = &wins[sw_list[i]];
        if (i == sw_sel) gfx_rrect16((cx + 2) * 16, (cy + 2) * 16, (sw_cell_w - 4) * 16, (sw_cell_h - 4) * 16, 10 * 16, col_accent, col_accent, 140, 16);
        if (fx_mem && sw_w[i]) gfx_blit(cx + (sw_cell_w - sw_w[i]) / 2, cy + 12 + (sw_th - sw_h[i]) / 2, sw_w[i], sw_h[i], sw_thumb(i), sw_w[i]);
        draw_mini_icon(w->type, cx + 12, cy + sw_cell_h - 30);
        gfx_clip_push(cx + 32, cy, sw_cell_w - 44, sw_cell_h);
        gfx_text(cx + 34, cy + sw_cell_h - 30, w->title, col_white, gfx_none);
        gfx_clip_pop();
    }
}

// -- the calendar under the clock
static int cal_on, cal_y, cal_m;                      // the month shown
static int rtc_year(void) {
    uint8_t sb = cmos_read(0x0B);
    int y = cmos_read(0x09);
    if (!(sb & 4)) y = bcd2bin(y);
    return 2000 + y;
}
static int dow(int y, int m, int d) {                 // 0 = sunday (sakamoto)
    static const int t[12] = { 0, 3, 2, 5, 0, 3, 5, 1, 4, 6, 2, 4 };
    if (m < 3) y--;
    return (y + y / 4 - y / 100 + y / 400 + t[m - 1] + d) % 7;
}
static int mdays(int y, int m) {
    static const int n[12] = { 31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31 };
    return m == 2 && ((y % 4 == 0 && y % 100) || y % 400 == 0) ? 29 : n[m - 1];
}
enum { cal_w = 266, cal_h = 262 };
static int clock_x(void) { char ct[40]; clock_text(ct); return gfx_w - 12 - gfx_text_w(users[current_user].name) - 20 - gfx_text_w(ct); }
static int cal_x(void) { int x = clock_x() - 60; return x + cal_w > gfx_w - 6 ? gfx_w - 6 - cal_w : x; }
static void cal_draw(void) {
    int x = cal_x(), y = taskbar_h + 4, hh, mm, dd, mo;
    win_shadow_draw(x, y, cal_w, cal_h, 120);
    gfx_rrect16(x * 16, y * 16, cal_w * 16, cal_h * 16, 10 * 16, 0x2B2B2B, 0x2B2B2B, 256, 16);
    static const char* const mname[12] = { "january", "february", "march", "april", "may", "june", "july", "august", "september", "october", "november", "december" };
    char t[32]; int n = 0; t[0] = 0;
    sb_str(t, &n, mname[cal_m - 1]); sb_str(t, &n, " "); sb_num(t, &n, (uint32_t)cal_y);
    gfx_text_font(font_bold, x + (cal_w - gfx_text_font_w(font_bold, t)) / 2, y + 12, t, col_white);
    gfx_text(x + 14, y + 12, "<", col_bar_text, gfx_none);
    gfx_text(x + cal_w - 22, y + 12, ">", col_bar_text, gfx_none);
    static const char* const wd[7] = { "mo", "tu", "we", "th", "fr", "sa", "su" };
    for (int i = 0; i < 7; i++) gfx_text(x + 14 + i * 34 + (24 - gfx_text_w(wd[i])) / 2, y + 44, wd[i], 0x8A8A8A, gfx_none);
    rtc_read(&hh, &mm, &dd, &mo);
    int first = (dow(cal_y, cal_m, 1) + 6) % 7, today = (cal_m == mo && cal_y == rtc_year()) ? dd : 0;
    for (int d = 1; d <= mdays(cal_y, cal_m); d++) {
        int k = first + d - 1, cx = x + 14 + (k % 7) * 34, cy = y + 70 + (k / 7) * 30;
        if (d == today) gfx_rrect16((cx - 2) * 16, (cy - 4) * 16, 28 * 16, 26 * 16, 13 * 16, col_accent, col_accent, 256, 16);
        n = 0; t[0] = 0; sb_num(t, &n, (uint32_t)d);
        gfx_text(cx + (24 - gfx_text_w(t)) / 2, cy + 1, t, d == today ? col_white : col_bar_text, gfx_none);
    }
}

// -- the right-click menu on the desktop
static const char* const ctx_lbl[7] = { "open terminal", "file manager", "photos", "change wallpaper", "cat wallpaper", "tile windows", "task manager" };
enum { ctx_n = 7, ctx_w = 200, ctx_ih = 26 };
static int ctx_on, ctx_x, ctx_y, ctx_sel = -1;
static void ctx_open(int x, int y) {
    ctx_on = 1; ctx_sel = -1;
    ctx_x = x + ctx_w > gfx_w ? gfx_w - ctx_w : x;
    ctx_y = y + ctx_n * ctx_ih + 10 > panel_y ? panel_y - ctx_n * ctx_ih - 10 : y;
    inv(ctx_x - 30, ctx_y - 30, ctx_w + 60, ctx_n * ctx_ih + 70);
}
static int ctx_at(int px, int py) {
    if (!in_rect(px, py, ctx_x, ctx_y + 5, ctx_w, ctx_n * ctx_ih)) return -1;
    return (py - ctx_y - 5) / ctx_ih;
}
static void ctx_hover(void) {
    if (!ctx_on) return;
    int s = ctx_at(mx, my);
    if (s != ctx_sel) { ctx_sel = s; inv(ctx_x, ctx_y, ctx_w, ctx_n * ctx_ih + 10); }
}
static void ctx_draw(void) {
    int h = ctx_n * ctx_ih + 10;
    win_shadow_draw(ctx_x, ctx_y, ctx_w, h, 110);
    gfx_rrect16(ctx_x * 16, ctx_y * 16, ctx_w * 16, h * 16, 8 * 16, 0x2B2B2B, 0x2B2B2B, 256, 16);
    for (int i = 0; i < ctx_n; i++) {
        int iy = ctx_y + 5 + i * ctx_ih;
        if (i == ctx_sel) gfx_rrect16((ctx_x + 4) * 16, iy * 16, (ctx_w - 8) * 16, ctx_ih * 16, 5 * 16, col_accent, col_accent, 256, 16);
        gfx_text(ctx_x + 14, iy + 5, ctx_lbl[i], i == ctx_sel ? col_white : col_bar_text, gfx_none);
    }
}
static void ph_set_wall(const char* name);
static void ctx_do(int i) {
    if (i == 0) wm_new(win_term);
    else if (i == 1) wm_new(win_files);
    else if (i == 2 || i == 3) wm_new(win_photos);
    else if (i == 4) { if (wall_photo[0]) ph_set_wall(""); }
    else if (i == 5) wm_tile();
    else if (i == 6) wm_new(win_tasks);
    inv_all();
}

static void extras_draw(void) {
    if (ctx_on) ctx_draw();
    if (cal_on) cal_draw();
    for (int i = 0; i < 3; i++) {                     // notifications, newest on top
        if (!nt[i].m[0]) continue;
        int x = gfx_w - nt_w - 14, y = taskbar_h + 12 + i * (nt_h + 10);
        win_shadow_draw(x, y, nt_w, nt_h, 110);
        gfx_rrect16(x * 16, y * 16, nt_w * 16, nt_h * 16, 10 * 16, 0x333333, 0x2B2B2B, 245, 16);
        gfx_mask(x + 12, y + 14, 36, 24, cat_mask, cat_w, cat_h, col_accent, 256);
        gfx_text_font(font_bold, x + 60, y + 8, "kittix", col_white);
        gfx_clip_push(x + 60, y, nt_w - 70, nt_h);
        gfx_text(x + 60, y + 27, nt[i].m, col_bar_text, gfx_none);
        gfx_clip_pop();
    }
    if (sw_on) sw_draw();
}
static void extras_tick(void) {
    for (int i = 0; i < 3; i++)
        if (nt[i].m[0] && (int)(pit_ticks - nt[i].until) >= 0) { nt[i].m[0] = 0; inv(gfx_w - nt_w - 40, taskbar_h, nt_w + 40, 3 * (nt_h + 10) + 30); }
}
static int extras_press(void) {                       // 1 = the click was used up here
    if (ctx_on) {
        int i = ctx_at(mx, my);
        ctx_on = 0; inv_all();
        if (i >= 0) ctx_do(i);
        return 1;
    }
    int on_clock = my < taskbar_h && mx >= clock_x() - 4 && mx < gfx_w - 12 - gfx_text_w(users[current_user].name) - 14;
    if (cal_on) {
        int x = cal_x(), y = taskbar_h + 4;
        if (in_rect(mx, my, x, y, cal_w, cal_h)) {
            if (my < y + 36 && (mx < x + 40 || mx > x + cal_w - 40)) {   // < or >: another month
                cal_m += mx < x + 40 ? -1 : 1;
                if (cal_m < 1) { cal_m = 12; cal_y--; }
                if (cal_m > 12) { cal_m = 1; cal_y++; }
                inv(x, y, cal_w, cal_h);
            }
            return 1;
        }
        cal_on = 0; inv_all();
        return on_clock;
    }
    if (on_clock) {
        int hh, mm, dd;
        rtc_read(&hh, &mm, &dd, &cal_m);
        cal_y = rtc_year(); cal_on = 1; inv_all();
        return 1;
    }
    return 0;
}
static int extras_key(int k) {                        // 1 = the key was used up here
    if (k == wk_alt_tab) {
        if (!sw_on) sw_open();
        else { sw_sel = (sw_sel + 1) % sw_n; inv_all(); }
        return 1;
    }
    if (k == wk_alt_up) {
        if (sw_on) { sw_on = 0; if (sw_sel < sw_n && wins[sw_list[sw_sel]].used) focus_window(sw_list[sw_sel]); inv_all(); }
        return 1;
    }
    if (k == 27 && (sw_on || ctx_on || cal_on)) { sw_on = ctx_on = cal_on = 0; inv_all(); return 1; }
    return sw_on;                                     // while switching, other keys do nothing
}

// ---------------------------------------------------------------- calculator
// fixed point: 6 decimals in a 64-bit number, so no floats (the kernel has none) and no libgcc 64-bit division
#define CS 1000000LL
#define CMAX 1000000000000000000LL                    // 10^12 with the 6 decimals
static long long c_acc, c_cur;
static int c_op, c_dec, c_fresh = 1, c_err;           // c_dec: 0 no point yet, 1 just the point, n+1 = n decimals typed
static long long sdiv64(long long a, long long b, long long* rem) {   // a / b, remainder's size in *rem
    unsigned long long ua = a < 0 ? (unsigned long long)-a : (unsigned long long)a, ub = b < 0 ? (unsigned long long)-b : (unsigned long long)b, q = 0, r = 0;
    for (int i = 63; i >= 0; i--) { r = r << 1 | (ua >> i & 1); if (r >= ub) { r -= ub; q |= 1ULL << i; } }
    if (rem) *rem = (long long)r;
    return (a < 0) != (b < 0) ? -(long long)q : (long long)q;
}
static long long cabs64(long long v) { return v < 0 ? -v : v; }
static long long c_apply(long long a, long long b, int op) {
    long long r = 0;
    if (op == '+') r = a + b;
    else if (op == '-') r = a - b;
    else if (op == '*') {                             // (ah + al) * (bh + bl), each part kept small enough
        long long ah = sdiv64(a, CS, 0), al = a - ah * CS, bh = sdiv64(b, CS, 0), bl = b - bh * CS;
        if (ah && cabs64(bh) > sdiv64(CMAX / CS, cabs64(ah), 0)) { c_err = 1; return 0; }
        r = ah * bh * CS + ah * bl + al * bh + sdiv64(al * bl, CS, 0);
    } else if (op == '/') {
        if (!b) { c_err = 1; return 0; }
        long long rem, q = sdiv64(a, b, &rem);        // whole part, then six digits by long division
        if (cabs64(q) >= CMAX / CS) { c_err = 1; return 0; }
        long long f = 0, ar = rem, ab = cabs64(b);
        for (int i = 0; i < 6; i++) { ar *= 10; f = f * 10 + sdiv64(ar, ab, &ar); }
        r = q * CS + ((a < 0) != (b < 0) ? -f : f);
    }
    if (cabs64(r) >= CMAX) c_err = 1;
    return r;
}
static void c_fmt(long long v, int dec, char* out) { // dec: as c_dec (0 = trim trailing zeros)
    int n = 0;
    if (v < 0) { out[n++] = '-'; v = -v; }
    long long frac, whole = sdiv64(v, CS, &frac);
    char t[24]; int k = 0;
    do { long long d; whole = sdiv64(whole, 10, &d); t[k++] = (char)('0' + d); } while (whole);
    while (k) out[n++] = t[--k];
    char f[6];
    for (int i = 5; i >= 0; i--) { long long d; frac = sdiv64(frac, 10, &d); f[i] = (char)('0' + d); }
    int last = 5;
    if (dec) last = dec - 2;
    else while (last >= 0 && f[last] == '0') last--;
    if (dec || last >= 0) out[n++] = '.';
    for (int i = 0; i <= last; i++) out[n++] = f[i];
    out[n] = 0;
}
static void calc_input(int c) {
    if (c == 'C') { c_acc = c_cur = 0; c_op = 0; c_dec = 0; c_fresh = 1; c_err = 0; return; }
    if (c_err) return;
    if (c >= '0' && c <= '9') {
        if (c_fresh) { c_cur = 0; c_dec = 0; c_fresh = 0; }
        if (!c_dec) { if (cabs64(c_cur) < CMAX / 10) c_cur = c_cur * 10 + (c - '0') * CS * (c_cur < 0 ? -1 : 1); }
        else if (c_dec <= 6) {
            long long pw = CS;
            for (int i = 0; i < c_dec; i++) pw = sdiv64(pw, 10, 0);
            c_cur += (c_cur < 0 ? -1 : 1) * (c - '0') * pw; c_dec++;
        }
    } else if (c == '.') { if (c_fresh) { c_cur = 0; c_fresh = 0; } if (!c_dec) c_dec = 1; }
    else if (c == 'n') c_cur = -c_cur;
    else if (c == '%') c_cur = sdiv64(c_cur, 100, 0);
    else if (c == '\b') {                             // drop the last digit typed
        if (c_fresh) return;
        if (c_dec > 1) {
            long long pw = CS, d;
            for (int i = 1; i < c_dec; i++) pw = sdiv64(pw, 10, 0);   // the place of the last decimal
            sdiv64(sdiv64(cabs64(c_cur), pw, 0), 10, &d);
            c_cur -= (c_cur < 0 ? -1 : 1) * d * pw; c_dec--;
        } else if (c_dec == 1) c_dec = 0;
        else c_cur = sdiv64(sdiv64(c_cur, CS, 0), 10, 0) * CS;
    } else if (c == '+' || c == '-' || c == '*' || c == '/' || c == '=') {
        if (c_op && !c_fresh) c_acc = c_apply(c_acc, c_cur, c_op);
        else if (!c_op) c_acc = c_cur;
        c_op = c == '=' ? 0 : c;
        if (c == '=') c_cur = c_acc;
        c_fresh = 1; c_dec = 0;
    }
}
static const char* const calc_lbl[20] = { "C", "+/-", "%", "/", "7", "8", "9", "x", "4", "5", "6", "-", "1", "2", "3", "+", "0", ".", "<", "=" };
static const char calc_code[20] = { 'C', 'n', '%', '/', '7', '8', '9', '*', '4', '5', '6', '-', '1', '2', '3', '+', '0', '.', '\b', '=' };
static void calc_cell(struct Win* w, int i, int* x, int* y, int* bw, int* bh) {
    int top = cl_y(w) + 96;
    *bw = (cl_w(w) - 20 - 3 * 8) / 4; *bh = (cl_y(w) + cl_h(w) - 10 - top - 4 * 8) / 5;
    *x = cl_x(w) + 10 + (i % 4) * (*bw + 8); *y = top + (i / 4) * (*bh + 8);
}
static void draw_calc(struct Win* w) {
    int ox = cl_x(w), oy = cl_y(w), cw = cl_w(w), ch = cl_h(w);
    gfx_fill(ox, oy, cw, ch, 0x1E1E1E);
    char t[40];
    if (c_err) strcpy(t, "error"); else c_fmt(c_cur, c_fresh ? 0 : c_dec, t);
    if (c_op && !c_err) {                             // the pending sum, small, above
        char a[44]; c_fmt(c_acc, 0, a);
        int n = (int)strlen(a); a[n++] = ' '; a[n++] = c_op == '*' ? 'x' : (char)c_op; a[n] = 0;
        gfx_text(ox + cw - 14 - gfx_text_w(a), oy + 14, a, 0x8A8A8A, gfx_none);
    }
    gfx_text_font(font_med, ox + cw - 14 - gfx_text_font_w(font_med, t), oy + 44, t, col_white);
    for (int i = 0; i < 20; i++) {
        int x, y, bw, bh;
        calc_cell(w, i, &x, &y, &bw, &bh);
        uint32_t c = i == 19 ? col_accent : (i % 4 == 3 || i < 3) ? 0x4A4A4A : 0x333333;
        gfx_rrect16(x * 16, y * 16, bw * 16, bh * 16, 10 * 16, c, c, 256, 16);
        gfx_text_font(font_bold, x + (bw - gfx_text_font_w(font_bold, calc_lbl[i])) / 2, y + (bh - gfx_font_h(font_bold)) / 2, calc_lbl[i], col_white);
    }
}
static void calc_press(struct Win* w) {
    for (int i = 0; i < 20; i++) {
        int x, y, bw, bh;
        calc_cell(w, i, &x, &y, &bw, &bh);
        if (in_rect(mx, my, x, y, bw, bh)) { calc_input(calc_code[i]); inv_win(w); return; }
    }
}
static void calc_key(int k) {
    if (k == '\n') k = '=';
    if (k == 27 || k == KEY_DEL) k = 'C';
    if (k == ',') k = '.';
    if ((k >= '0' && k <= '9') || k == '.' || k == '+' || k == '-' || k == '*' || k == '/' || k == '=' || k == '%' || k == 'C' || k == '\b') calc_input(k);
}

// ---------------------------------------------------------------- task manager
// uptime, memory, and every window (programs marked), each with an end button
static void tasks_row(struct Win* w, int i, int* x, int* y) { *x = cl_x(w) + 12; *y = cl_y(w) + 150 + i * 30; }
static void tasks_bar(int x, int y, const char* label, uint32_t used, uint32_t total, const char* val) {
    gfx_text(x, y, label, col_bar_text, gfx_none);
    int bw = 220, f = total ? (int)((used >> 4) * (uint32_t)bw / ((total >> 4) ? (total >> 4) : 1)) : 0;
    if (total < 16) f = total ? (int)(used * (uint32_t)bw / total) : 0;
    gfx_rrect16((x + 110) * 16, (y + 3) * 16, bw * 16, 12 * 16, 6 * 16, 0x3A3A3A, 0x3A3A3A, 256, 16);
    if (f > 0) gfx_rrect16((x + 110) * 16, (y + 3) * 16, (f < 12 ? 12 : f) * 16, 12 * 16, 6 * 16, 0x62A0EA, col_accent, 256, 16);
    gfx_text(x + 344, y, val, col_bar_text, gfx_none);
}
static void draw_tasks(struct Win* w) {
    int ox = cl_x(w), oy = cl_y(w), cw = cl_w(w), ch = cl_h(w);
    gfx_fill(ox, oy, cw, ch, 0x1E1E1E);
    char t[64]; int n = 0; t[0] = 0;
    uint32_t up = pit_ticks / PIT_HZ;
    sb_str(t, &n, "up "); sb_num(t, &n, up / 3600); sb_str(t, &n, "h "); sb_num(t, &n, up / 60 % 60); sb_str(t, &n, "m "); sb_num(t, &n, up % 60); sb_str(t, &n, "s");
    gfx_text_font(font_bold, ox + 12, oy + 12, wm_cpu[0] ? wm_cpu : "processor", col_white);
    gfx_text(ox + 12, oy + 36, t, col_bar_text, gfx_none);
    n = 0; t[0] = 0; sb_num(t, &n, heap_offset / 1024); sb_str(t, &n, " / "); sb_num(t, &n, heap_size / 1024); sb_str(t, &n, " kb");
    tasks_bar(ox + 12, oy + 66, "file memory", heap_offset, heap_size, t);
    int run = 0;
    for (int k = 0; k < PROG_MAX; k++) if (prog_state(k) == 1) run++;
    n = 0; t[0] = 0; sb_num(t, &n, (uint32_t)run); sb_str(t, &n, " of "); sb_num(t, &n, PROG_MAX);
    tasks_bar(ox + 12, oy + 90, "programs", (uint32_t)run, PROG_MAX, t);
    n = 0; t[0] = 0; sb_num(t, &n, ram_free_size >> 20); sb_str(t, &n, " mb of free memory");
    gfx_text(ox + 12, oy + 114, t, 0x8A8A8A, gfx_none);
    gfx_hline(ox + 12, oy + 138, cw - 24, 0x333333);
    int row = 0;
    for (int i = 0; i < win_max; i++) {
        struct Win* v = &wins[i];
        if (!v->used) continue;
        int x, y;
        tasks_row(w, row++, &x, &y);
        if (y + 26 > oy + ch) break;
        draw_mini_icon(v->type, x, y + 4);
        gfx_clip_push(x + 24, y, cw - 220, 26);
        gfx_text(x + 26, y + 4, v->title, col_white, gfx_none);
        gfx_clip_pop();
        n = 0; t[0] = 0;
        if (task_of(i) >= 0) sb_str(t, &n, "program, ");
        sb_str(t, &n, "desktop "); sb_num(t, &n, (uint32_t)(v->desk + 1));
        gfx_text(ox + cw - 84 - gfx_text_w(t), y + 4, t, 0x8A8A8A, gfx_none);
        if (v != w) {
            gfx_rrect16((ox + cw - 70) * 16, y * 16, 56 * 16, 24 * 16, 12 * 16, 0x8C2B2B, 0x8C2B2B, 256, 16);
            gfx_text(ox + cw - 70 + (56 - gfx_text_w("end")) / 2, y + 4, "end", col_white, gfx_none);
        }
    }
}
static void tasks_press(struct Win* w) {
    int row = 0;
    for (int i = 0; i < win_max; i++) {
        if (!wins[i].used) continue;
        int x, y;
        tasks_row(w, row++, &x, &y);
        if (&wins[i] != w && in_rect(mx, my, cl_x(w) + cl_w(w) - 70, y, 56, 24)) { wm_close(i); inv_all(); return; }
        if (in_rect(mx, my, x, y, cl_w(w) - 100, 26)) { wins[i].desk = wm_cur; focus_window(i); inv_all(); return; }
    }
}

// ---------------------------------------------------------------- packages
// a window over pkg (pkg.c): every package installed or in the repository, with install / remove,
// and refresh / upgrade all. pkg does the work exactly as on the command line; its last lines show
// at the bottom. it runs in the foreground, so the desktop waits while it downloads.
enum { pk_max = 64, pk_bar = 44, pk_row_h = 40, pk_foot = 70 };
static struct pkg_row pk_rows[pk_max];
static int pk_n, pk_avail;
static char pk_msg[3][100];
static char pk_find[32];                              // the search box
static int pk_show[pk_max], pk_nshow;                 // the rows that match it
static int pk_has(const char* s, const char* q) {
    int n = (int)strlen(q);
    for (; *s; s++) { int k = 0; while (k < n && (s[k] | 32) == (q[k] | 32)) k++; if (k == n) return 1; }
    return !n;
}
static void pkgs_load(void) {
    pk_n = pkg_rows(pk_rows, pk_max);
    pk_avail = 0; pk_nshow = 0;
    for (int i = 0; i < pk_n; i++) {
        if (pk_rows[i].avail[0]) pk_avail = 1;
        if (pk_has(pk_rows[i].name, pk_find) || pk_has(pk_rows[i].desc, pk_find)) pk_show[pk_nshow++] = i;
    }
}
static void pk_button(int x, int y, int bw, const char* t, uint32_t c) {
    gfx_rrect16(x * 16, y * 16, bw * 16, 24 * 16, 12 * 16, c, c, 256, 16);
    gfx_text(x + (bw - gfx_text_w(t)) / 2, y + 4, t, col_white, gfx_none);
}
static int pk_top;                                    // the first package shown: the wheel and up / down scroll
// y of row i, or -1 when it doesn't show
static int pk_row_y(struct Win* w, int i) {
    if (i >= 0) { i -= pk_top; if (i < 0) return -1; }
    int y = cl_y(w) + pk_bar + 8 + (i + 1) * pk_row_h; // the first row is kittix itself, always there
    return y + pk_row_h > cl_y(w) + cl_h(w) - pk_foot ? -1 : y;
}
static void draw_pkgs(struct Win* w) {
    int ox = cl_x(w), oy = cl_y(w), cw = cl_w(w), ch = cl_h(w);
    gfx_fill(ox, oy, cw, ch, 0x1E1E1E);
    pk_button(ox + 12, oy + 10, 110, "refresh list", 0x3A3A3A);
    pk_button(ox + 130, oy + 10, 110, "upgrade all", 0x3A3A3A);
    gfx_rrect16((ox + 252) * 16, (oy + 10) * 16, (cw - 264) * 16, 24 * 16, 12 * 16, 0x2A2A2A, 0x444444, 256, 16);
    gfx_text(ox + 266, oy + 14, pk_find[0] ? pk_find : pk_avail ? "type to search" : "refresh to see what you can install", pk_find[0] ? col_white : 0x8A8A8A, gfx_none);
    if (pk_find[0]) gfx_fill(ox + 267 + gfx_text_w(pk_find), oy + 15, 2, 15, col_white);
    gfx_hline(ox, oy + pk_bar, cw, 0x333333);
    {
        const char* nv = 0;
        int y = pk_row_y(w, -1), st = sys_newer(&nv), n = 0;
        char v[80]; v[0] = 0;
        sb_str(v, &n, KITTIX_VERSION); sb_str(v, &n, st ? " -> " : " installed"); if (st) sb_str(v, &n, nv);
        if (y >= 0) {                                 // else the window is too small for any row
        gfx_text_font(font_bold, ox + 12, y + 2, "kittix", col_white);
        gfx_text(ox + 12, y + 20, st == 2 ? "installed: restart to use it" : "the system itself", 0x8A8A8A, gfx_none);
        gfx_text(ox + cw - 106 - gfx_text_w(v), y + 10, v, col_bar_text, gfx_none);
        if (st == 1) pk_button(ox + cw - 92, y + 6, 80, "update", col_accent);
        }
    }
    int fit = (ch - pk_foot - pk_bar - 8) / pk_row_h - 1, area = fit * pk_row_h;
    if (pk_top > pk_nshow - fit) pk_top = pk_nshow - fit;
    if (pk_top < 0) pk_top = 0;
    if (fit > 0 && pk_nshow > fit)                    // how far down we are
        gfx_rrect16((ox + cw - 7) * 16, (oy + pk_bar + 8 + pk_row_h + area * pk_top / pk_nshow) * 16, 4 * 16, area * fit / pk_nshow * 16, 2 * 16, 0x6A6A6A, 0x6A6A6A, 256, 16);
    for (int i = pk_top; i < pk_nshow; i++) {
        int y = pk_row_y(w, i);
        if (y < 0) break;
        struct pkg_row* r = &pk_rows[pk_show[i]];
        gfx_text_font(font_bold, ox + 12, y + 2, r->name, col_white);
        char v[80]; int n = 0; v[0] = 0;
        if (r->inst[0]) { sb_str(v, &n, r->inst); sb_str(v, &n, pkg_newer(r->avail, r->inst) ? " -> " : " installed"); if (pkg_newer(r->avail, r->inst)) sb_str(v, &n, r->avail); }
        else sb_str(v, &n, r->avail);
        int up = pkg_newer(r->avail, r->inst), vx = ox + cw - 106 - (up ? 88 : 0) - gfx_text_w(v);
        gfx_clip_push(ox + 12, y + 18, vx - ox - 24, 20);   // the description stops before the version
        gfx_text(ox + 12, y + 20, r->desc, 0x8A8A8A, gfx_none);
        gfx_clip_pop();
        gfx_text(vx, y + 10, v, col_bar_text, gfx_none);
        if (up) pk_button(ox + cw - 180, y + 6, 80, "update", col_accent);
        pk_button(ox + cw - 92, y + 6, 80, r->inst[0] ? "remove" : "install", r->inst[0] ? 0x8C2B2B : col_accent);
    }
    gfx_hline(ox, oy + ch - pk_foot, cw, 0x333333);
    for (int k = 0; k < 3; k++) gfx_text(ox + 12, oy + ch - pk_foot + 8 + k * 20, pk_msg[k], col_bar_text, gfx_none);
}
static struct Win* pk_win;
static uint32_t pk_tick;
static void pk_progress(uint32_t got) {               // while pkg downloads: how much has arrived
    if (pit_ticks - pk_tick < PIT_HZ / 10) return;
    pk_tick = pit_ticks;
    char t[48]; int n = 0; t[0] = 0;
    sb_str(t, &n, "downloading: "); sb_num(t, &n, got / 1024); sb_str(t, &n, " kb");
    strcpy(pk_msg[1], t);
    inv_win(pk_win); render();
}
static void pkgs_do(struct Win* w, const char* cmd) {
    static char out[2048];
    { int n = 0; pk_msg[0][0] = 0; sb_str(pk_msg[0], &n, "working: pkg "); sb_str(pk_msg[0], &n, cmd); }
    pk_msg[1][0] = pk_msg[2][0] = 0;
    inv_win(w); render();                             // show it before the download blocks
    pk_win = w; pk_tick = 0; http_progress = pk_progress;
    pkg_run(cmd, out, sizeof out);
    http_progress = 0;
    pk_msg[0][0] = 0;
    for (const char* l = out; *l; ) {                 // keep the last three lines
        int k = 0;
        while (l[k] && l[k] != '\n') k++;
        if (k) {
            memcpy(pk_msg[0], pk_msg[1], 100); memcpy(pk_msg[1], pk_msg[2], 100);
            int c = k < 99 ? k : 99; memcpy(pk_msg[2], l, (uint32_t)c); pk_msg[2][c] = 0;
        }
        l += k; if (*l) l++;
    }
    pkgs_load();
    inv_win(w);
}
static void pkgs_press(struct Win* w) {
    int ox = cl_x(w), oy = cl_y(w), cw = cl_w(w);
    if (in_rect(mx, my, ox + 12, oy + 10, 110, 24)) { pkgs_do(w, "refresh"); return; }
    if (in_rect(mx, my, ox + 130, oy + 10, 110, 24)) { pkgs_do(w, "upgrade"); return; }
    const char* nv;
    if (in_rect(mx, my, ox + cw - 92, pk_row_y(w, -1) + 6, 80, 24) && sys_newer(&nv) == 1) { pkgs_do(w, "upgrade kittix"); return; }
    for (int i = pk_top; i < pk_nshow; i++) {
        int y = pk_row_y(w, i);
        if (y < 0) break;
        struct pkg_row* r = &pk_rows[pk_show[i]];
        int up = pkg_newer(r->avail, r->inst) && in_rect(mx, my, ox + cw - 180, y + 6, 80, 24);
        if (!up && !in_rect(mx, my, ox + cw - 92, y + 6, 80, 24)) continue;
        char c[48]; int n = 0; c[0] = 0;
        sb_str(c, &n, r->inst[0] && !up ? "remove " : "install "); sb_str(c, &n, r->name);   // install of an installed package = update it
        pkgs_do(w, c);
        return;
    }
}
static void pkgs_key(struct Win* w, int k) {           // typing goes to the search box
    int n = (int)strlen(pk_find);
    if (k == KEY_UP || k == KEY_DOWN) { pk_top += k == KEY_DOWN ? 1 : -1; inv_win(w); return; }
    pk_top = 0;
    if (k == '\b' && n) pk_find[n - 1] = 0;
    else if (k == 27) pk_find[0] = 0;
    else if (k >= 32 && k < 127 && n < 30) { pk_find[n] = (char)k; pk_find[n + 1] = 0; }
    else return;
    pkgs_load();
    inv_win(w);
}

// ---------------------------------------------------------------- hex viewer
// any file as bytes: offset, 16 bytes in hex, the same 16 as text. read-only, and straight from the file,
// so it is always current. the box at the top opens a path (/... or ~/...) or jumps to a hex offset.
enum { hx_bar = 34, hx_foot = 26 };
static char hx_msg[64];
static uint32_t hx_size(const struct Win* w) {       // 0 also when there is no file (any more)
    if (!note_has_file(w)) return 0;
    return w->fnode->size ? w->fnode->size : (uint32_t)strlen(w->fnode->data);
}
static int hx_rows(const struct Win* w) { int r = (cl_h(w) - hx_bar - hx_foot - 24) / 16; return r < 1 ? 1 : r; }
static void hx_move(struct Win* w, int to) {          // w->cx: the selected byte, w->scroll: the first row shown
    int n = (int)hx_size(w), rows = hx_rows(w);
    if (to > n - 1) to = n - 1;
    if (to < 0) to = 0;
    w->cx = to;
    if (to / 16 < w->scroll) w->scroll = to / 16;
    if (to / 16 >= w->scroll + rows) w->scroll = to / 16 - rows + 1;
}
static void hx_show(struct Win* w, struct FSNode* f) {
    int n = 0; char t[64]; t[0] = 0;
    w->fnode = f; w->fnode_gen = f->gen; w->cx = w->scroll = 0;
    sb_str(t, &n, "hex - "); sb_str(t, &n, f->name); t[31] = 0;
    strcpy(w->title, t);
    hx_msg[0] = 0;
}
static void hex_open(struct FSNode* f) { int s = wm_new(win_hex); if (s >= 0) hx_show(&wins[s], f); }
static void hx_hex(char* b, int* n, uint32_t v, int digits) { while (digits--) b[(*n)++] = "0123456789abcdef"[v >> (4 * digits) & 15]; b[*n] = 0; }
static void draw_hex(struct Win* w) {
    int ox = cl_x(w), oy = cl_y(w), cw = cl_w(w), ch = cl_h(w);
    gfx_fill(ox, oy, cw, ch, 0x1E1E1E);
    gfx_rrect16((ox + 10) * 16, (oy + 5) * 16, (cw - 20) * 16, 24 * 16, 12 * 16, 0x2A2A2A, 0x444444, 256, 16);
    gfx_text(ox + 24, oy + 9, w->len ? w->line : "type a path to open, or a hex offset to jump to, then press enter", w->len ? col_white : 0x8A8A8A, gfx_none);
    if (w->len) gfx_fill(ox + 25 + gfx_text_w(w->line), oy + 10, 2, 15, col_white);
    gfx_hline(ox, oy + hx_bar, cw, 0x333333);
    int n = (int)hx_size(w), rows = hx_rows(w), y0 = oy + hx_bar + 24;
    if (w->cx >= n) hx_move(w, w->cx);                // the file shrank
    gfx_text_mono(ox + 96, oy + hx_bar + 5, "0  1  2  3  4  5  6  7   8  9  a  b  c  d  e  f", 0x6A6A6A, gfx_none);
    const uint8_t* d = n ? (const uint8_t*)w->fnode->data : 0;
    for (int r = 0; r < rows && (w->scroll + r) * 16 < n; r++) {
        int at = (w->scroll + r) * 16, y = y0 + r * 16, k = 0;
        char t[12];
        hx_hex(t, &k, (uint32_t)at, 8);
        gfx_text_mono(ox + 10, y, t, 0x6A9955, gfx_none);
        for (int i = 0; i < 16 && at + i < n; i++) {
            uint8_t b = d[at + i];
            int x = ox + 88 + i * 24 + (i >= 8 ? 8 : 0), tx = ox + 492 + i * 8, on = at + i == w->cx;
            uint32_t c = on ? col_white : !b ? 0x5A5A5A : b >= 32 && b < 127 ? 0xE8E8E8 : 0xCE9178;
            if (on) { gfx_fill(x - 2, y, 20, 16, col_accent); gfx_fill(tx, y, 8, 16, col_accent); }
            k = 0; hx_hex(t, &k, b, 2);
            gfx_text_mono(x, y, t, c, gfx_none);
            gfx_glyph(tx, y, b >= 32 && b < 127 ? (char)b : '.', c, gfx_none);
        }
    }
    gfx_fill(ox, oy + ch - hx_foot, cw, hx_foot, 0x2B2B2B);
    char s[160]; int k = 0; s[0] = 0;
    if (hx_msg[0]) sb_str(s, &k, hx_msg);
    else if (w->fnode && !note_has_file(w)) sb_str(s, &k, "the file was deleted");
    else if (!n) sb_str(s, &k, w->fnode ? "empty file" : "no file open");
    else {                                            // the selected byte, alone and with the ones after it (little-endian)
        uint32_t v = 0;
        for (int i = 3; i >= 0; i--) v = v << 8 | (w->cx + i < n ? d[w->cx + i] : 0);
        sb_str(s, &k, "offset "); hx_hex(s, &k, (uint32_t)w->cx, 8);
        sb_str(s, &k, " of "); hx_hex(s, &k, (uint32_t)n, 8);
        sb_str(s, &k, "    byte "); sb_num(s, &k, v & 255);
        if (w->cx + 1 < n) { sb_str(s, &k, "    16-bit "); sb_num(s, &k, v & 65535); }
        if (w->cx + 3 < n) { sb_str(s, &k, "    32-bit "); sb_num(s, &k, v); }
    }
    gfx_text(ox + 10, oy + ch - hx_foot + 5, s, col_bar_text, gfx_none);
}
static void hex_press(struct Win* w) {
    int r = my - cl_y(w) - hx_bar - 24, x = mx - cl_x(w), c = -1;
    if (r < 0 || r / 16 >= hx_rows(w)) return;
    if (x >= 492 && x < 620) c = (x - 492) / 8;
    else if (x >= 86 && x < 86 + 8 * 24) c = (x - 86) / 24;
    else if (x >= 94 + 8 * 24 && x < 94 + 16 * 24) c = (x - 94) / 24;
    int to = (w->scroll + r / 16) * 16 + c;
    if (c >= 0 && to < (int)hx_size(w)) { w->cx = to; hx_msg[0] = 0; inv_win(w); }
}
static void hex_key(struct Win* w, int k) {
    int page = hx_rows(w) * 16;
    hx_msg[0] = 0;
    if (k == KEY_LEFT) hx_move(w, w->cx - 1);
    else if (k == KEY_RIGHT) hx_move(w, w->cx + 1);
    else if (k == KEY_UP) { if (w->cx >= 16) hx_move(w, w->cx - 16); }
    else if (k == KEY_DOWN) { if (w->cx + 16 < (int)hx_size(w)) hx_move(w, w->cx + 16); }
    else if (k == KEY_PGUP) hx_move(w, w->cx - page);
    else if (k == KEY_PGDN) hx_move(w, w->cx + page);
    else if (k == KEY_HOME) hx_move(w, 0);
    else if (k == KEY_END) hx_move(w, 0x7FFFFFFF);
    else if (k == '\b') { if (w->len) w->line[--w->len] = 0; }
    else if (k == 27) { w->len = 0; w->line[0] = 0; }
    else if (k == '\n' && w->len) {
        if (w->line[0] == '/' || w->line[0] == '~') {
            struct FSNode* f = vfs_lookup(w->line);
            if (!f || f->is_dir) strcpy(hx_msg, f ? "that is a folder" : "no such file");
            else hx_show(w, f);
        } else {
            uint32_t v = 0; int bad = 0;
            for (const char* p = w->line[0] == '0' && w->line[1] == 'x' ? w->line + 2 : w->line; *p; p++) {
                int d = *p >= '0' && *p <= '9' ? *p - '0' : (*p | 32) >= 'a' && (*p | 32) <= 'f' ? (*p | 32) - 87 : -1;
                if (d < 0 || v >> 28) bad = 1;
                v = v << 4 | (uint32_t)(d & 15);
            }
            if (bad) strcpy(hx_msg, "not a path (/... or ~/...) or a hex offset");
            else if (v >= hx_size(w)) strcpy(hx_msg, "past the end of the file");
            else hx_move(w, (int)v);
        }
        if (!hx_msg[0]) { w->len = 0; w->line[0] = 0; }
    } else if (k >= 32 && k < 127 && w->len < 90) { w->line[w->len++] = (char)k; w->line[w->len] = 0; }
    inv_win(w);
}

// ---------------------------------------------------------------- ide
// write c, build it with cc (programs/cc.c) and run it: line numbers, colours, undo, find, and a build
// error puts the cursor on its line. one window; its text stays when the window closes, so nothing
// unsaved is lost until another user opens it, or kittix stops. cc runs as a task (prog.c) whose output comes to ide_out.
// shortcut: one file at a time and no selection or clipboard (kittix has none yet); add with a system
// clipboard. tabs in a file become 4 spaces.
enum { ide_bar = 34, ide_outh = 96, ide_foot = 22, ide_gut = 48, ide_max = 1 << 20, ide_undo_n = 8192 };
static char* ide_t; static int ide_n, ide_cap;        // the text
static int ide_cur, ide_top, ide_left, ide_want;      // cursor, first line and column shown, the column up / down aim for
static char ide_path[100], ide_open_path[100], ide_find[64];   // the path box, the file being edited, the find box
static int ide_focus;                                 // keys go to: 0 the text, 1 the path box, 2 the find box
static int ide_dirty, ide_sure, ide_run, ide_errline; // ide_sure: asked once about losing changes
static char ide_out[4096], ide_msg[96]; static int ide_on, ide_user = -1;   // ide_user: whose text this is
static struct { int pos; char c, ins; uint16_t grp; } ide_un[ide_undo_n]; static int ide_un_n; static uint16_t ide_grp;

static int ide_room(int n) {                          // room for n characters. 0 = too big or out of memory
    if (n < ide_cap) return 1;
    if (n >= ide_max) return 0;
    int c = n * 2 < 16384 ? 16384 : n * 2;
    char* t = (char*)kmalloc((size_t)c);
    if (!t) return 0;
    if (ide_t) { memcpy(t, ide_t, (uint32_t)ide_n); kfree(ide_t); }
    ide_t = t; ide_cap = c;
    return 1;
}
static void ide_log(int pos, char c, int ins) {
    if (ide_un_n == ide_undo_n) { memmove(ide_un, ide_un + ide_undo_n / 2, sizeof ide_un / 2); ide_un_n = ide_undo_n / 2; }   // forget the oldest half
    ide_un[ide_un_n].pos = pos; ide_un[ide_un_n].c = c; ide_un[ide_un_n].ins = (char)ins; ide_un[ide_un_n++].grp = ide_grp;
}
static void ide_raw_ins(int p, char c) { memmove(ide_t + p + 1, ide_t + p, (uint32_t)(ide_n - p)); ide_t[p] = c; ide_n++; }
static void ide_raw_del(int p) { memmove(ide_t + p, ide_t + p + 1, (uint32_t)(ide_n - p - 1)); ide_n--; }
static void ide_ins(char c) {
    if (!ide_room(ide_n + 1)) { strcpy(ide_msg, "the file is too big"); return; }
    ide_log(ide_cur, c, 1); ide_raw_ins(ide_cur++, c);
    ide_dirty = 1; ide_errline = 0;
}
static void ide_del(int p) {
    if (p < 0 || p >= ide_n) return;
    ide_log(p, ide_t[p], 0); ide_raw_del(p);
    ide_cur = p; ide_dirty = 1; ide_errline = 0;
}
static void ide_undo(void) {
    if (!ide_un_n) { strcpy(ide_msg, "nothing to undo"); return; }
    uint16_t g = ide_un[ide_un_n - 1].grp;
    while (ide_un_n && ide_un[ide_un_n - 1].grp == g) {
        int p = ide_un[--ide_un_n].pos;
        if (ide_un[ide_un_n].ins) { ide_raw_del(p); ide_cur = p; }
        else { ide_raw_ins(p, ide_un[ide_un_n].c); ide_cur = p + 1; }   // fits: the text was this long before
    }
    ide_dirty = 1;
}
static int ide_bol(int p) { while (p > 0 && ide_t[p - 1] != '\n') p--; return p; }
static int ide_eol(int p) { while (p < ide_n && ide_t[p] != '\n') p++; return p; }
static int ide_line_at(int p) { int l = 0; for (int i = 0; i < p; i++) l += ide_t[i] == '\n'; return l; }
static int ide_line_start(int l) {                    // past the last line: the last line
    int p = 0;
    while (l > 0 && p < ide_n) if (ide_t[p++] == '\n') l--;
    return ide_bol(p);
}
static int ide_rows(const struct Win* w) { int r = (cl_h(w) - ide_bar - ide_outh - ide_foot - 8) / 16; return r < 1 ? 1 : r; }
static int ide_cols(const struct Win* w) { int c = (cl_w(w) - ide_gut - 8) / 8; return c < 1 ? 1 : c; }
static void ide_see(const struct Win* w) {            // scrolls so the cursor shows
    int l = ide_line_at(ide_cur), c = ide_cur - ide_bol(ide_cur), rows = ide_rows(w), cols = ide_cols(w);
    if (l < ide_top) ide_top = l;
    if (l >= ide_top + rows) ide_top = l - rows + 1;
    if (c < ide_left) ide_left = c;
    if (c >= ide_left + cols) ide_left = c - cols + 1;
}
static void ide_load(struct FSNode* f) {              // f: the file, or 0 for a new one at ide_path
    int n = f ? (int)(f->size ? f->size : strlen(f->data)) : 0, k = 0;
    for (int i = 0; i < n; i++) {
        if (!f->data[i]) { strcpy(ide_msg, "not a text file: open it in the hex viewer"); return; }
        k += f->data[i] == '\t' ? 4 : 1;
    }
    if (!ide_room(k + 1)) { strcpy(ide_msg, "the file is too big"); return; }
    ide_n = 0;
    for (int i = 0; i < n; i++) {
        if (f->data[i] == '\t') { memset(ide_t + ide_n, ' ', 4); ide_n += 4; }
        else if (f->data[i] != '\r') ide_t[ide_n++] = f->data[i];
    }
    ide_cur = ide_top = ide_left = ide_want = ide_un_n = ide_dirty = ide_errline = ide_focus = ide_on = 0;
    ide_out[0] = 0;
    if (f) fm_path(f, ide_path, sizeof ide_path);
    strcpy(ide_open_path, ide_path);
    strcpy(ide_msg, f ? "opened" : "new file: ctrl+s creates it");
}
static int ide_ask(void) {                            // 1 = there are changes to lose, and we only just said so
    if (!ide_dirty || ide_sure) return 0;
    ide_sure = 1; strcpy(ide_msg, "unsaved changes! ctrl+s saves them; do that again to throw them away");
    return 1;
}
static void ide_open(struct FSNode* f) {              // from the file manager
    int s = wm_new(win_ide);
    if (s < 0) return;
    char p[100];
    fm_path(f, p, sizeof p);
    if (strcmp(p, ide_open_path) && !ide_ask()) { ide_sure = 0; ide_load(f); }
    inv_win(&wins[s]);
}
static void ide_init(void) {                          // the window opened
    ide_focus = 0;
    if (ide_open_path[0] && ide_user == current_user) return;   // still has its text from last time
    ide_user = current_user; ide_dirty = ide_sure = 0;
    static const char hello[] = "// type here. ctrl+r builds and runs it.\nint main() {\n    print(\"hello from kittix!\\n\");\n    return 0;\n}\n";
    struct FSNode* f = vfs_lookup("~/main.c");
    if (f && f->is_dir) f = 0;
    fm_path(user_home(current_user), ide_path, 80); strcpy(ide_path + strlen(ide_path), "/main.c");
    ide_load(f);
    if (!f && ide_room(sizeof hello)) { ide_n = (int)sizeof hello - 1; memcpy(ide_t, hello, (uint32_t)ide_n); }
}
static void ide_enter_path(void) {
    if (!ide_path[0]) { strcpy(ide_path, ide_open_path); ide_focus = 0; return; }
    struct FSNode* f = vfs_lookup(ide_path);
    if (f && f->is_dir) { strcpy(ide_msg, "that is a folder"); return; }
    if (ide_ask()) return;
    ide_sure = 0;
    ide_load(f);
}
static int ide_save(void) {
    struct FSNode* f = vfs_lookup(ide_open_path);
    if (!f) { vfs_touch(ide_open_path); f = vfs_lookup(ide_open_path); }
    if (!f || f->is_dir) { strcpy(ide_msg, "can't create that file (is the folder there, and yours?)"); return 0; }
    if (!vfs_can_write(f)) { strcpy(ide_msg, "permission denied"); return 0; }
    if (!vfs_write(f, ide_t, (uint32_t)ide_n)) { strcpy(ide_msg, "out of memory: not saved"); return 0; }
    f->size = 0;                                      // text, as notepad leaves it
    fm_path(f, ide_open_path, sizeof ide_open_path); strcpy(ide_path, ide_open_path);
    ide_dirty = ide_sure = 0;
    strcpy(ide_msg, "saved");
    return 1;
}
static void ide_put(const char* s, int n) { for (int i = 0; i < n && ide_on < (int)sizeof ide_out - 1; i++) ide_out[ide_on++] = s[i]; ide_out[ide_on] = 0; }
static void ide_build(struct Win* w, int run) {
    int slot = (int)(w - wins);
    if (task_of(slot) >= 0 || !ide_save()) return;
    int l = (int)strlen(ide_open_path);
    ide_on = 0; ide_out[0] = 0; ide_errline = 0;
    if (l < 3 || strcmp(ide_open_path + l - 2, ".c")) { strcpy(ide_msg, "saved, but only .c files can be built"); return; }
    if (l > 88) { strcpy(ide_msg, "saved, but the path is too long for cc"); return; }
    for (int i = 0; i < l; i++) if (ide_open_path[i] == ' ') { strcpy(ide_msg, "saved, but cc can't take a path with spaces"); return; }
    struct FSNode* cc = vfs_lookup("/bin/cc");
    if (!cc) { strcpy(ide_msg, "/bin/cc is missing"); return; }
    const char* err;
    prog_gui = &wm_hooks;
    int t = prog_start(cc, "cc", ide_open_path, 1, &err);
    if (t < 0) { strcpy(ide_msg, err); return; }
    t_term[t] = slot; t_app[t] = -1; t_px[t] = 0;
    ide_run = run;
    strcpy(ide_msg, "building...");
}
// cc ended. r: what went wrong, in words (0 = it built)
static void ide_built(struct Win* w, const char* r) {
    if (!r) {
        strcpy(ide_msg, "built");
        if (!ide_run) return;
        for (int i = 0; i < win_max; i++) if (wins[i].used && wins[i].type == win_term && !memcmp(wins[i].title, "run: ", 5)) wm_close(i);   // the last run
        char cmd[100], t[128];
        strcpy(cmd, ide_open_path); cmd[strlen(cmd) - 2] = 0;
        int s = term_launch(cmd), n = 0;
        if (s < 0) { strcpy(ide_msg, "built, but there are too many windows open to run it"); return; }
        const char* name = cmd;
        for (const char* c = cmd; *c; c++) if (*c == '/') name = c + 1;
        t[0] = 0; sb_str(t, &n, "run: "); sb_str(t, &n, name); t[31] = 0;
        strcpy(wins[s].title, t);
        return;
    }
    strcpy(ide_msg, "the build failed");
    if (!ide_on) ide_put(r, (int)strlen(r));
    int pl = (int)strlen(ide_open_path), line = 0;    // "<path>:<line>: error: ..."
    if (strncmp(ide_out, ide_open_path, (size_t)pl) || ide_out[pl] != ':') return;
    for (const char* p = ide_out + pl + 1; *p >= '0' && *p <= '9' && line < 1000000; p++) line = line * 10 + *p - '0';
    if (line) { ide_cur = ide_line_start(line - 1); ide_want = ide_focus = 0; ide_errline = line; ide_see(w); }
}
static void ide_find_next(struct Win* w, int from) {
    int l = (int)strlen(ide_find);
    if (!l) return;
    for (int i = 0; i < ide_n; i++) {
        int p = (from + i) % ide_n, k = 0;
        while (k < l && p + k < ide_n && lc(ide_t[p + k]) == lc(ide_find[k])) k++;
        if (k < l) continue;
        ide_cur = p; ide_want = p - ide_bol(p); ide_see(w); ide_msg[0] = 0;
        return;
    }
    strcpy(ide_msg, "not found");
}

static const char* const ide_btns[3] = { "save", "build", "run" };
static void ide_btn(const struct Win* w, int i, int* x, int* y) { *x = cl_x(w) + cl_w(w) - 10 - (3 - i) * 72; *y = cl_y(w) + 5; }
static int ide_word(int c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_'; }
static int ide_in(const char* const* list, const char* s, int n) {
    for (int i = 0; list[i]; i++) if ((int)strlen(list[i]) == n && !memcmp(list[i], s, (uint32_t)n)) return 1;
    return 0;
}
static uint32_t ide_word_col(const char* s, int n) {
    static const char* const kw[] = { "int", "char", "void", "unsigned", "long", "const", "static", "if", "else", "while", "for", "do",
        "return", "break", "continue", "sizeof", "struct", "enum", 0 };
    static const char* const lib[] = { "print", "print_int", "getkey", "pollkey", "sleep_ms", "ticks_ms", "readfile", "writefile", "clear", "random",
        "open_window", "present", "mouse", "RGB", "strlen", "strcmp", "atoi", "readline", "fill_rect", "write", "exit", 0 };
    return s[0] >= '0' && s[0] <= '9' ? 0xB5CEA8 : ide_in(kw, s, n) ? 0x569CD6 : ide_in(lib, s, n) ? 0xDCDCAA : 0xD4D4D4;
}
static void draw_ide(struct Win* w) {
    int ox = cl_x(w), oy = cl_y(w), cw = cl_w(w), ch = cl_h(w), rows = ide_rows(w), cols = ide_cols(w);
    int focused = wm_focus() == (int)(w - wins), blink = focused && ((pit_ticks / 50) & 1) == 0;
    int n = 0, bx, by; char t[160];
    gfx_fill(ox, oy, cw, ch, 0x1E1E1E);
    // the path box and the buttons
    ide_btn(w, 0, &bx, &by);
    gfx_rrect16((ox + 10) * 16, by * 16, (bx - ox - 18) * 16, 24 * 16, 12 * 16, 0x2A2A2A, ide_focus == 1 ? 0x666666 : 0x3A3A3A, 256, 16);
    gfx_clip_push(ox + 20, oy, bx - ox - 38, ide_bar);
    t[0] = 0; sb_str(t, &n, ide_path); if (ide_dirty && ide_focus != 1) sb_str(t, &n, "  (not saved)");
    gfx_text(ox + 22, oy + 9, t, col_white, gfx_none);
    if (ide_focus == 1 && blink) gfx_fill(ox + 23 + gfx_text_w(ide_path), oy + 10, 2, 15, col_white);
    gfx_clip_pop();
    for (int i = 0; i < 3; i++) { ide_btn(w, i, &bx, &by); pk_button(bx, by, 66, ide_btns[i], i == 2 ? 0x2E8B3C : 0x3A3A3A); }
    gfx_hline(ox, oy + ide_bar, cw, 0x333333);
    // the text, coloured from its very start: a /* comment can begin far above the screen
    enum { code, line_c, block_c, hash, str };        // what we are in; str: a "..." or '...' that ends with quote
    int y0 = oy + ide_bar + 4, line = 0, col = 0, in = code, from = 0, cl = ide_line_at(ide_cur);   // from: where it began
    char quote = 0;
    uint32_t c = 0;
    gfx_clip_push(ox, oy + ide_bar + 1, cw, rows * 16 + 6);
    for (int i = 0; i <= ide_n && line < ide_top + rows; i++) {
        int y = y0 + (line - ide_top) * 16, vis = line >= ide_top;
        if (!col && vis) {                            // its number, and a mark behind the cursor's or the error's line
            if (line + 1 == ide_errline) gfx_fill(ox + ide_gut - 4, y, cw - ide_gut + 4, 16, 0x5A1D1D);
            else if (line == cl && focused) gfx_fill(ox + ide_gut - 4, y, cw - ide_gut + 4, 16, 0x282828);
            int k = 0; char num[12]; num[0] = 0;
            sb_num(num, &k, (uint32_t)line + 1);
            gfx_text_mono(ox + ide_gut - 12 - 8 * k, y, num, line == cl ? 0xC6C6C6 : 0x6A6A6A, gfx_none);
        }
        if (i == ide_cur && vis && !ide_focus && blink && col >= ide_left) gfx_fill(ox + ide_gut + (col - ide_left) * 8, y, 2, 16, col_white);
        if (i == ide_n) break;
        char a = ide_t[i], b = i + 1 < ide_n ? ide_t[i + 1] : 0;
        if (a == '\n') { line++; col = 0; if (in != block_c) in = code; continue; }
        if (in == code) {
            from = i;
            if (a == '/' && b == '/') in = line_c;
            else if (a == '/' && b == '*') in = block_c;
            else if (a == '"' || a == '\'') { in = str; quote = a; }
            else if (a == '#') in = hash;
            else if (!ide_word(a)) c = 0xD4D4D4;
            else if (!i || !ide_word(ide_t[i - 1])) { int e = i; while (e < ide_n && ide_word(ide_t[e])) e++; c = ide_word_col(ide_t + i, e - i); }
        }
        if (in != code) c = in == hash ? 0xC586C0 : in == str ? 0xCE9178 : 0x6A9955;
        if (vis && col >= ide_left && col - ide_left < cols && a != ' ') gfx_glyph(ox + ide_gut + (col - ide_left) * 8, y, a, c, gfx_none);
        col++;
        if (in == block_c && a == '/' && i > from + 2 && ide_t[i - 1] == '*') in = code;
        if (in == str && a == quote && i > from) { int s = i - 1; while (s > from && ide_t[s] == '\\') s--; if ((i - 1 - s) % 2 == 0) in = code; }   // not a \" inside it
    }
    gfx_clip_pop();
    // what the build said
    int py = oy + ch - ide_foot - ide_outh, lines = 0;
    gfx_fill(ox, py, cw, ide_outh, 0x181818);
    gfx_hline(ox, py, cw, 0x333333);
    gfx_clip_push(ox + 8, py, cw - 16, ide_outh);
    if (!ide_out[0]) gfx_text(ox + 10, py + 8, "ctrl+s save    ctrl+b build    ctrl+r run    ctrl+z undo    ctrl+f find    ctrl+o open", 0x7A7A7A, gfx_none);
    for (const char* p = ide_out; *p && lines < 5; lines++) {
        int k = 0;
        while (p[k] && p[k] != '\n' && k < 150) { t[k] = p[k]; k++; }
        t[k] = 0;
        gfx_text_mono(ox + 10, py + 6 + lines * 17, t, ide_errline ? 0xF48771 : 0xC8C8C8, gfx_none);
        p += k; if (*p == '\n') p++;
    }
    gfx_clip_pop();
    // status line
    int sy = oy + ch - ide_foot;
    gfx_fill(ox, sy, cw, ide_foot, ide_focus == 2 ? 0x3A3A3A : 0x2B2B2B);
    n = 0; t[0] = 0;
    sb_str(t, &n, "line "); sb_num(t, &n, (uint32_t)cl + 1); sb_str(t, &n, ", column "); sb_num(t, &n, (uint32_t)(ide_cur - ide_bol(ide_cur)) + 1);
    gfx_text(ox + cw - 10 - gfx_text_w(t), sy + 3, t, col_bar_text, gfx_none);
    n = 0; t[0] = 0;
    if (ide_focus == 2) { sb_str(t, &n, "find: "); sb_str(t, &n, ide_find); sb_str(t, &n, "_    "); if (!ide_msg[0]) sb_str(t, &n, "(enter: next, esc: done)"); }
    sb_str(t, &n, ide_msg);
    gfx_text(ox + 10, sy + 3, t, col_bar_text, gfx_none);
}
static void ide_press(struct Win* w) {
    int bx, by;
    inv_win(w);
    for (int i = 0; i < 3; i++) {
        ide_btn(w, i, &bx, &by);
        if (!in_rect(mx, my, bx, by, 66, 24)) continue;
        if (i) ide_build(w, i == 2); else ide_save();
        return;
    }
    ide_btn(w, 0, &bx, &by);
    if (in_rect(mx, my, cl_x(w) + 10, by, bx - cl_x(w) - 18, 24)) { ide_focus = 1; ide_msg[0] = 0; return; }
    int r = my - cl_y(w) - ide_bar - 4, c = (mx - cl_x(w) - ide_gut + 4) / 8;
    if (r < 0 || r / 16 >= ide_rows(w)) return;
    int p = ide_line_start(ide_top + r / 16), e = ide_eol(p);
    p += (c < 0 ? 0 : c) + ide_left;
    ide_cur = p > e ? e : p;
    ide_want = ide_cur - ide_bol(ide_cur);
    ide_focus = 0;
    strcpy(ide_path, ide_open_path);
}
static void ide_key(struct Win* w, int k) {
    if (k != '\n' || ide_focus != 1) ide_sure = 0;    // enter in the path box: the answer to "unsaved changes"
    ide_msg[0] = 0;
    inv_win(w);
    if (k == wk_ctrl_s) { ide_save(); return; }
    if (k == wk_ctrl('b')) { ide_build(w, 0); return; }
    if (k == wk_ctrl('r')) { ide_build(w, 1); return; }
    if (k == wk_ctrl('o')) { ide_focus = 1; ide_path[0] = 0; return; }
    if (k == wk_ctrl('f')) { ide_focus = 2; ide_find[0] = 0; return; }
    if (k == wk_ctrl('z')) { ide_undo(); ide_want = ide_cur - ide_bol(ide_cur); ide_see(w); return; }
    if (ide_focus) {                                  // typing in the path or the find box
        char* b = ide_focus == 1 ? ide_path : ide_find;
        int l = (int)strlen(b), max = ide_focus == 1 ? 98 : 62;
        if (k == 27) { if (ide_focus == 1) strcpy(ide_path, ide_open_path); ide_focus = 0; }
        else if (k == '\n') { if (ide_focus == 1) ide_enter_path(); else ide_find_next(w, ide_cur + 1); }
        else if (k == '\b') { if (l) b[l - 1] = 0; }
        else if (k >= 32 && k < 127 && l < max) { b[l] = (char)k; b[l + 1] = 0; if (ide_focus == 2) ide_find_next(w, ide_cur); }
        return;
    }
    ide_grp++;                                        // each key is one undo step
    int bol = ide_bol(ide_cur), eol = ide_eol(ide_cur), page = ide_rows(w) - 1;
    int blank = 1;                                    // only spaces before the cursor on its line
    for (int i = bol; i < ide_cur; i++) if (ide_t[i] != ' ') blank = 0;
    int dl = k == KEY_UP ? -1 : k == KEY_DOWN ? 1 : k == KEY_PGUP ? -page : k == KEY_PGDN ? page : 0;
    if (dl) {
        int p = ide_line_start(ide_line_at(ide_cur) + dl), e = ide_eol(p);
        ide_cur = p + ide_want > e ? e : p + ide_want;
        ide_see(w);
        return;
    }
    if (k == KEY_LEFT) { if (ide_cur) ide_cur--; }
    else if (k == KEY_RIGHT) { if (ide_cur < ide_n) ide_cur++; }
    else if (k == KEY_HOME) { int f = bol; while (f < eol && ide_t[f] == ' ') f++; ide_cur = ide_cur == f ? bol : f; }   // the first letter, then column 1
    else if (k == KEY_END) ide_cur = eol;
    else if (k == KEY_DEL) ide_del(ide_cur);
    else if (k == '\b') { for (int m = blank && ide_cur > bol ? (ide_cur - bol - 1) % 4 + 1 : 1; m > 0; m--) ide_del(ide_cur - 1); }   // in the indent: one step back
    else if (k == '\t') { for (int m = 4 - (ide_cur - bol) % 4; m > 0; m--) ide_ins(' '); }
    else if (k == '\n') {                             // keeps the indent, one deeper after a {
        int in = 0;
        while (bol + in < ide_cur && ide_t[bol + in] == ' ') in++;
        if (ide_cur > bol && ide_t[ide_cur - 1] == '{') in += 4;
        ide_ins('\n');
        while (in-- > 0) ide_ins(' ');
    } else if (k >= 32 && k < 127) {
        if (k == '}' && blank) for (int m = ide_cur - bol < 4 ? ide_cur - bol : 4; m > 0; m--) ide_del(ide_cur - 1);   // alone on its line: one step back out
        ide_ins((char)k);
    } else return;
    ide_want = ide_cur - ide_bol(ide_cur);
    ide_see(w);
}

// ---------------------------------------------------------------- photos
// .jpg / .png pictures off fat partitions (fat.c): a grid of thumbnails, one big, or the wallpaper.
// memory: big_mem past the remote's part holds the file, the thumbnails, the scaled view and the picture.
enum { ph_max = 96, ph_tw = 160, ph_th = 120, ph_cw = 180, ph_ch = 156, ph_bar = 36 };
#define PH_FILE_MAX (24u << 20)
#define PH_FILE  ((uint8_t*)(big_mem + BIG_RM_BYTES))
#define PH_THUMB ((uint32_t*)(big_mem + BIG_RM_BYTES + PH_FILE_MAX))
#define PH_VIEW  (PH_THUMB + ph_max * ph_tw * ph_th)
#define PH_PIX   (PH_VIEW + gfx_max_w * gfx_max_h)
#define PH_PIX_BYTES (big_mem + BIG_BYTES - (uint32_t)PH_PIX)
static struct Pic ph_list[ph_max];
static signed char ph_thumb[ph_max];                  // 0 not made yet, 1 made, -1 can't be read
static int ph_n, ph_view = -1, ph_sel, ph_loaded = -1;
static int ph_iw, ph_ih, ph_orient;                   // the decoded picture as stored, and its exif turn (1..8)
static int ph_vw, ph_vh, ph_vfor = -1, ph_vcw, ph_vah; // the view cache: its size, and what it was made for

// exif orientation of a jpeg (phones store pictures sideways and say so here). 1 = as stored
static int jpeg_orient(const uint8_t* d, int n) {
    for (int i = 2; i + 4 < n && d[i] == 0xFF;) {
        int m = d[i + 1], len = d[i + 2] << 8 | d[i + 3];
        if (m == 0xDA || len < 2) break;              // the picture data starts: no exif
        if (m == 0xE1 && len > 16 && i + 2 + len <= n && !memcmp(d + i + 4, "Exif\0\0", 6)) {
            const uint8_t* t = d + i + 10;
            int tl = len - 8, le = t[0] == 'I';
#define G16(o) (le ? t[o] | t[(o) + 1] << 8 : t[o] << 8 | t[(o) + 1])
            int ifd = le ? G16(4) | G16(6) << 16 : G16(6) | G16(4) << 16;
            if (ifd < 8 || ifd + 2 > tl) return 1;
            for (int k = 0, cnt = G16(ifd); k < cnt && ifd + 14 + k * 12 <= tl; k++)
                if (G16(ifd + 2 + k * 12) == 0x0112) return G16(ifd + 10 + k * 12);
#undef G16
            return 1;
        }
        i += 2 + len;
    }
    return 1;
}

static int ph_w(void) { return ph_orient >= 5 ? ph_ih : ph_iw; }   // the size the right way up
static int ph_h(void) { return ph_orient >= 5 ? ph_iw : ph_ih; }
static uint32_t ph_px(int x, int y) {                // a pixel of the picture the right way up
    int W = ph_iw, H = ph_ih, sx = x, sy = y;
    switch (ph_orient) {
        case 2: sx = W - 1 - x; break;
        case 3: sx = W - 1 - x; sy = H - 1 - y; break;
        case 4: sy = H - 1 - y; break;
        case 5: sx = y; sy = x; break;
        case 6: sx = y; sy = H - 1 - x; break;
        case 7: sx = W - 1 - y; sy = H - 1 - x; break;
        case 8: sx = W - 1 - y; sy = x; break;
    }
    return PH_PIX[sy * W + sx];
}

// part (sx0, sy0, sw, sh) of the picture into dst (dw x dh, pitch dp), averaging up to 4x4 samples per pixel
static int ph_xs[gfx_max_w * 4];
static void ph_scale(uint32_t* dst, int dp, int dw, int dh, int sx0, int sy0, int sw, int sh) {
    if (dw <= 0 || dh <= 0 || sw <= 0 || sh <= 0 || dw > gfx_max_w) return;
    int k = sw / dw;
    k = k > 4 ? 4 : k < 1 ? 1 : k;
    for (int x = 0; x < dw * k; x++) ph_xs[x] = sx0 + (2 * x + 1) * sw / (2 * dw * k);
    for (int y = 0; y < dh; y++) {
        int ys[4];
        for (int j = 0; j < k; j++) ys[j] = sy0 + (2 * (y * k + j) + 1) * sh / (2 * dh * k);
        for (int x = 0; x < dw; x++) {
            uint32_t r = 0, g = 0, b = 0;
            for (int j = 0; j < k; j++)
                for (int i = 0; i < k; i++) { uint32_t c = ph_px(ph_xs[x * k + i], ys[j]); r += c >> 16 & 255; g += c >> 8 & 255; b += c & 255; }
            uint32_t kk = (uint32_t)(k * k);
            dst[y * dp + x] = (r / kk) << 16 | (g / kk) << 8 | b / kk;
        }
    }
}
static void ph_cover(uint32_t* dst, int dp, int dw, int dh) {   // fills dw x dh, cutting off what sticks out
    int W = ph_w(), H = ph_h(), sw = W, sh = H;
    if (W * dh > H * dw) sw = H * dw / dh; else sh = W * dh / dw;
    ph_scale(dst, dp, dw, dh, (W - sw) / 2, (H - sh) / 2, sw, sh);
}

static int ph_decode(const struct Pic* p) {          // the file into PH_PIX. 1 = ok
    if (!big_mem) return 0;
    int n = pic_read(p, PH_FILE, PH_FILE_MAX);
    if (n <= 0) return 0;
    if (!jpeg_decode(PH_FILE, n, PH_PIX, (int)(PH_PIX_BYTES / 4), &ph_iw, &ph_ih)) ph_orient = jpeg_orient(PH_FILE, n);
    else if (!png_decode(PH_FILE, n, PH_PIX, (int)PH_PIX_BYTES, &ph_iw, &ph_ih)) ph_orient = 1;
    else return 0;
    if (ph_orient < 1 || ph_orient > 8) ph_orient = 1;
    return ph_iw > 0 && ph_ih > 0;
}
static int ph_load(int i) {
    if (ph_loaded == i) return 1;
    ph_loaded = ph_decode(&ph_list[i]) ? i : -1;
    return ph_loaded == i;
}

static int wall_photo_make(void) {                    // the chosen picture, filling the wallpaper
    static struct Pic all[ph_max];
    int n = pics_find(all, ph_max);
    for (int i = 0; i < n; i++)
        if (!strcmp(all[i].name, wall_photo)) {
            ph_loaded = -1;
            if (!ph_decode(&all[i])) return 0;
            ph_cover(wall_buf(), gfx_w, gfx_w, gfx_h);
            return 1;
        }
    return 0;
}

static void photos_open(void) {
    ph_n = pics_find(ph_list, ph_max);
    for (int i = 0; i < ph_max; i++) ph_thumb[i] = 0;
    ph_view = -1; ph_sel = 0; ph_loaded = -1; ph_vfor = -1;
}

// toolbar buttons. viewing: back, <, >, set as wallpaper. the grid: cat wallpaper (when a photo is the wallpaper)
static const char* const ph_lbl[5] = { "back", "<", ">", "set as wallpaper", "cat wallpaper" };
static int ph_btn(struct Win* w, int i, int* x, int* y, int* bw) {
    *y = cl_y(w) + 5;
    if (i == 4) { *bw = gfx_text_w(ph_lbl[4]) + 24; *x = cl_x(w) + cl_w(w) - *bw - 8; return ph_view < 0 && wall_photo[0]; }
    int bx = cl_x(w) + 8;
    for (int k = 0; k < i; k++) bx += gfx_text_w(ph_lbl[k]) + 24 + 6;
    *x = bx; *bw = gfx_text_w(ph_lbl[i]) + 24;
    return ph_view >= 0;
}
static int ph_cols(struct Win* w) { int c = (cl_w(w) - 16) / ph_cw; return c < 1 ? 1 : c; }

// -- the scroll wheel: whatever is under the pointer
static void web_page_by(struct Win* w, int d);
static void wm_wheel(int dz) {
    int slot = win_at(mx, my);
    if (slot < 0 || wm_menu || ctx_on) return;
    struct Win* w = &wins[slot];
    if (w->type == win_files) { w->scroll += dz * 40; if (w->scroll < 0) w->scroll = 0; }
    else if (w->type == win_web) web_page_by(w, dz * 3);
    else if (w->type == win_pkgs) pk_top += dz;       // draw_pkgs keeps it in range
    else if (w->type == win_hex) { int m = ((int)hx_size(w) + 15) / 16 - hx_rows(w); w->scroll += dz * 3; if (w->scroll > m) w->scroll = m; if (w->scroll < 0) w->scroll = 0; }
    else if (w->type == win_ide) { int m = ide_line_at(ide_n); ide_top += dz * 3; if (ide_top > m) ide_top = m; if (ide_top < 0) ide_top = 0; }
    else if (w->type == win_photos && !ph_n) return;
    else if (w->type == win_photos && ph_view >= 0) { ph_view = (ph_view + (dz > 0 ? 1 : ph_n - 1)) % ph_n; ph_sel = ph_view; }
    else if (w->type == win_photos) {
        int c = ph_cols(w), rows = (ph_n + c - 1) / c, mxs = rows * ph_ch + 20 - (cl_h(w) - ph_bar);
        w->scroll += dz * 60;
        if (w->scroll > mxs) w->scroll = mxs;
        if (w->scroll < 0) w->scroll = 0;
    } else return;
    inv_win(w);
}

static void ph_cell(struct Win* w, int i, int* x, int* y) {
    int c = ph_cols(w), x0 = cl_x(w) + (cl_w(w) - c * ph_cw) / 2;
    *x = x0 + (i % c) * ph_cw + (ph_cw - ph_tw) / 2;
    *y = cl_y(w) + ph_bar + 10 + (i / c) * ph_ch - w->scroll;
}

static void draw_photos(struct Win* w) {
    int ox = cl_x(w), oy = cl_y(w), cw = cl_w(w), ch = cl_h(w);
    gfx_fill(ox, oy, cw, ch, ph_view >= 0 ? 0x101010 : 0x1E1E1E);
    gfx_fill(ox, oy, cw, ph_bar, 0x2B2B2B);
    gfx_hline(ox, oy + ph_bar - 1, cw, 0x141414);
    for (int i = 0; i < 5; i++) {
        int bx, by, bw;
        if (!ph_btn(w, i, &bx, &by, &bw)) continue;
        uint32_t c = i == 3 ? col_accent : 0x454545;
        gfx_rrect16(bx * 16, by * 16, bw * 16, 26 * 16, 13 * 16, c, c, 256, 16);
        gfx_text(bx + 12, by + 5, ph_lbl[i], col_white, gfx_none);
    }
    if (!big_mem) { gfx_text(ox + 12, oy + ph_bar + 12, "photos need more memory than this pc has free.", col_bar_text, gfx_none); return; }
    if (ph_view >= 0) {
        int bx, by, bw;
        ph_btn(w, 3, &bx, &by, &bw);
        gfx_clip_push(bx + bw + 12, oy, ox + cw - bx - bw - 20, ph_bar);
        gfx_text(bx + bw + 14, oy + 10, ph_list[ph_view].name, col_bar_text, gfx_none);
        gfx_clip_pop();
        int ah = ch - ph_bar;
        if (ph_vfor != ph_view || ph_vcw != cw || ph_vah != ah) {   // scale it to fit, once per picture and size
            ph_vfor = ph_view; ph_vcw = cw; ph_vah = ah; ph_vw = ph_vh = 0;
            if (ph_load(ph_view)) {
                int vw = cw, vh = ph_h() * cw / ph_w();
                if (vh > ah) { vh = ah; vw = ph_w() * ah / ph_h(); }
                if (vw > 0 && vh > 0 && vw <= gfx_max_w && vh <= gfx_max_h) { ph_scale(PH_VIEW, vw, vw, vh, 0, 0, ph_w(), ph_h()); ph_vw = vw; ph_vh = vh; }
            }
        }
        if (ph_vw) gfx_blit(ox + (cw - ph_vw) / 2, oy + ph_bar + (ah - ph_vh) / 2, ph_vw, ph_vh, PH_VIEW, ph_vw);
        else gfx_text(ox + 12, oy + ph_bar + 12, "can't open this picture (only baseline jpeg and png).", col_bar_text, gfx_none);
        return;
    }
    char t[48]; int n = 0; t[0] = 0;
    sb_num(t, &n, (uint32_t)ph_n); sb_str(t, &n, ph_n == 1 ? " picture" : " pictures");
    gfx_text(ox + 12, oy + 10, t, col_bar_text, gfx_none);
    if (!ph_n) {
        static const char* const help[4] = { "no pictures found.", "kittix looks for .jpg and .png files in the top folder, and in a folder called",
                                             "pictures, of every fat partition: put them in the project's pictures folder and",
                                             "build.bat copies them to the efi partition. in a vm, run-vm.bat attaches them." };
        for (int i = 0; i < 4; i++) gfx_text(ox + 16, oy + ph_bar + 16 + i * 20, help[i], i ? 0x9A9A9A : col_white, gfx_none);
        return;
    }
    gfx_clip_push(ox, oy + ph_bar, cw, ch - ph_bar);
    for (int i = 0; i < ph_n; i++) {
        int x, y;
        ph_cell(w, i, &x, &y);
        if (y + ph_ch < oy + ph_bar || y > oy + ch) continue;
        if (i == ph_sel) gfx_rrect16((x - 5) * 16, (y - 5) * 16, (ph_tw + 10) * 16, (ph_th + 34) * 16, 8 * 16, col_accent, col_accent, 110, 16);
        if (ph_thumb[i] == 1) gfx_blit(x, y, ph_tw, ph_th, PH_THUMB + i * ph_tw * ph_th, ph_tw);
        else {
            gfx_fill(x, y, ph_tw, ph_th, 0x2E2E2E);
            const char* s = ph_thumb[i] ? "can't open" : "...";
            gfx_text(x + (ph_tw - gfx_text_w(s)) / 2, y + ph_th / 2 - 8, s, 0x8A8A8A, gfx_none);
        }
        gfx_clip_push(x, y + ph_th + 4, ph_tw, 20);
        int tw = gfx_text_w(ph_list[i].name);
        gfx_text(tw < ph_tw ? x + (ph_tw - tw) / 2 : x, y + ph_th + 5, ph_list[i].name, 0xD0D0D0, gfx_none);
        gfx_clip_pop();
    }
    gfx_clip_pop();
}

static void ph_show(struct Win* w, int i) {           // keep picture i on screen in the grid
    int x, y, top = cl_y(w) + ph_bar, bot = cl_y(w) + cl_h(w);
    ph_cell(w, i, &x, &y);
    if (y - 10 < top) w->scroll -= top - (y - 10);
    if (y + ph_ch > bot) w->scroll += y + ph_ch - bot;
    if (w->scroll < 0) w->scroll = 0;
}
static void ph_set_wall(const char* name) {
    notify(name[0] ? "wallpaper changed" : "back to the cat wallpaper");
    strcpy(wall_photo, name);
    wm_conf_save();
    wall_w = 0;                                       // compose() remakes it
    inv_all();
}

static void photos_press(struct Win* w) {
    for (int i = 0; i < 5; i++) {
        int bx, by, bw;
        if (!ph_btn(w, i, &bx, &by, &bw) || !in_rect(mx, my, bx, by, bw, 26)) continue;
        if (i == 0) ph_view = -1;
        else if (i == 1 || i == 2) { ph_view = (ph_view + (i == 1 ? ph_n - 1 : 1)) % ph_n; ph_sel = ph_view; }
        else if (i == 3) ph_set_wall(ph_list[ph_view].name);
        else ph_set_wall("");
        inv_win(w);
        return;
    }
    if (ph_view >= 0 || my < cl_y(w) + ph_bar) return;
    for (int i = 0; i < ph_n; i++) {
        int x, y;
        ph_cell(w, i, &x, &y);
        if (in_rect(mx, my, x, y, ph_tw, ph_th + 24)) { ph_sel = ph_view = i; inv_win(w); return; }
    }
}

static void photos_key(struct Win* w, int k) {
    if (!ph_n) return;
    if (ph_view >= 0) {
        if (k == 27 || k == '\b') ph_view = -1;
        else if (k == KEY_LEFT || k == KEY_RIGHT) { ph_view = (ph_view + (k == KEY_LEFT ? ph_n - 1 : 1)) % ph_n; ph_sel = ph_view; }
        else if (k == 'w') ph_set_wall(ph_list[ph_view].name);
        return;
    }
    int c = ph_cols(w), s = ph_sel;
    if (k == KEY_LEFT) s--;
    else if (k == KEY_RIGHT) s++;
    else if (k == KEY_UP) s -= c;
    else if (k == KEY_DOWN) s += c;
    else if (k == '\n') { ph_view = ph_sel; return; }
    if (s >= 0 && s < ph_n) { ph_sel = s; ph_show(w, s); }
}

// one thumbnail per call while the grid is open. 1 = more to do
static int photos_poll(void) {
    int s = game_slot(win_photos);
    if (s < 0 || ph_view >= 0 || wins[s].desk != wm_cur || wins[s].minimized) return 0;
    for (int i = 0; i < ph_n; i++) {
        if (ph_thumb[i]) continue;
        // shortcut: a big jpeg takes a moment to decode and the desktop waits for it; fine for a few dozen pictures
        if (ph_load(i)) { ph_cover(PH_THUMB + i * ph_tw * ph_th, ph_tw, ph_tw, ph_th); ph_thumb[i] = 1; }
        else ph_thumb[i] = -1;
        inv_win(&wins[s]);
        return 1;
    }
    return 0;
}

// ---------------------------------------------------------------- the phone remote
// mouse moves (absolute) and button changes, from the mouse or a phone tap
static void ctx_open(int x, int y);
static void snap_drop(void);
static void wm_wheel(int dz);
static void mouse_apply(int nx, int ny, int buttons) {
    if (nx < 0) nx = 0;
    if (ny < 0) ny = 0;
    if (nx > gfx_w - 1) nx = gfx_w - 1;
    if (ny > gfx_h - 1) ny = gfx_h - 1;
    int moved = nx != mx || ny != my, was = mbtn;
    mx = nx; my = ny;
    if (moved && (mbtn & 1)) on_motion();             // a drag reaches its new spot before the button lets go
    mbtn = buttons;
    if ((mbtn & 1) && !(was & 1)) on_press();
    if ((mbtn & 2) && !(was & 2) && !wm_menu && my >= taskbar_h && my < panel_y) {   // right-click: mines, or the desktop menu
        int slot = win_at(mx, my);
        if (slot >= 0 && wins[slot].type == win_mines) { if (slot != wm_focus()) focus_window(slot); mines_flag(&wins[slot]); }
        else if (slot < 0) ctx_open(mx, my);
    }
    if (!(mbtn & 1) && (was & 1)) { snap_drop(); drag = 0; }
    if (moved && !(was & 1)) on_motion();
}

// the screen for the phone: 32x32 tiles that changed since the last call (all of them when full),
// each as tile x, tile y (u16) and runs of { count - 1 (u8), rgb565 (u16) }. header: width, height (u16), tile size (u8)
// shortcut: one phone at a time; a second one would take the first one's updates
enum { rm_tile = 32, rm_max = 1 << 20 };
static int rm_w, rm_h;
static int remote_frame_make(const uint8_t** out, int full) {
    uint16_t* rm_prev = (uint16_t*)big_mem;           // in ram past the kernel: too big for its bss
    uint8_t* rm_out = (uint8_t*)big_mem + gfx_max_w * gfx_max_h * 2;
    if (!big_mem) { *out = (const uint8_t*)""; return 0; }
    if (full && rm_w) notify("a phone is connected (remote control)");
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

void cmd_wm(const char* args) {
    if (print_hook != (void*)0) { print("wm: already running\n"); return; }
    if (redir_active || g_stdin_data != (void*)0) {
        print("wm: cannot be used in a pipe or redirect\n");
        return;
    }
    wm_conf_load();
    int rw = pref_w, rh = pref_h;
    if (args[0] != '\0' && !parse_res(args, &rw, &rh)) {
        print("usage: wm [WIDTHxHEIGHT]    e.g. wm 1920x1080 (default: the last size used, 1024x768 at first)\n");
        return;
    }
    if (!gfx_open(rw, rh)) {
        print("wm: could not start the gui");
        if (args[0] != '\0') { print(" at "); print(args); }
        print(".\n");
        print("it needs a bochs-vbe display (qemu -vga std, bochs, virtualbox) or, on real hardware,\n");
        print("a vesa bios offering that size in 32-bit colour (boot in bios/csm mode, not uefi).\n");
        print("640x480 up to 1920x1080 are accepted; try wm 1024x768 or wm 800x600. see README.md.\n");
        return;
    }

    for (int i = 0; i < win_max; i++) wins[i].used = 0;
    wm_count = 0;
    wm_cur = 0;
    wm_mode = 0;
    wm_menu = 0;
    wm_quit = 0;
    wm_serial = 0;
    drag = 0;
    sel_icon = -1;
    mbtn = 0;
    mx = gfx_w / 2;
    my = gfx_h / 2;
    cpu_get_brand(wm_cpu);
    clock_update();

    wm_new(win_term);
    int cc = wm_new(win_info);
    if (cc >= 0) { wins[cc].x = 360; wins[cc].y = 200; wm_clamp(&wins[cc]); }   // peeks out from behind the terminal
    wm_cycle();                  // focus the terminal (the first window) again

    cursor_enable(0);
    has_mouse = input_open();
    remote_frame = remote_frame_make;
    rm_w = 0;                                         // the phone gets a whole screen first
    { char hi[48]; int n = 0; hi[0] = 0; sb_str(hi, &n, "welcome, "); sb_str(hi, &n, users[current_user].name); notify(hi); }
    if (kfs_warning[0]) notify(kfs_warning);
    pkgs_load();                                      // updates known from the last pkg refresh (no network here)
    { int up = 0; for (int i = 0; i < pk_n; i++) if (pkg_newer(pk_rows[i].avail, pk_rows[i].inst)) up++;
      if (up) { char t[64]; int n = 0; t[0] = 0; sb_num(t, &n, (uint32_t)up); sb_str(t, &n, up == 1 ? " package update: applications > packages" : " package updates: applications > packages"); notify(t); } }
    { const char* nv; if (sys_newer(&nv) == 1) { char t[64]; int n = 0; t[0] = 0; sb_str(t, &n, "kittix "); sb_str(t, &n, nv); sb_str(t, &n, " is out: open packages"); notify(t); } }
    inv_all();
    render();
    gfx_cursor(mx, my, cur_arrow);

    uint32_t last_tick = 0xFFFFFFFFu;
    while (!wm_quit) {
        int moved = 0, k;

        while ((k = input_key()) != 0) {
            wm_handle_key(k);
            if (k >= 2000 || k == 27 || wm_mode || wm_menu) {
                inv_all();                              // shortcuts can change anything
            } else {
                int f = wm_focus();                     // plain typing only touches the focused window
                if (f >= 0) inv_win(&wins[f]);
                inv(0, 0, gfx_w, taskbar_h);
            }
        }

        struct mouse_evt e;
        while (input_mouse(&e)) {
            frac_x += e.dx * mouse_speed;              // speed is in half pixels per count
            frac_y += e.dy * mouse_speed;
            int nx = mx + frac_x / 2, ny = my + frac_y / 2;
            frac_x %= 2; frac_y %= 2;
            mouse_apply(nx, ny, e.buttons);
            if (e.dz) wm_wheel(e.dz);
            moved = 1;
        }
        int rx, ry, rb, rk;                            // taps and keys from the phone (`remote`)
        while (remote_event(&rx, &ry, &rb, &rk)) {
            if (rk) { wm_handle_key(rk); inv_all(); }
            else { mouse_apply(rx, ry, rb); moved = 1; }
        }

        uint32_t t = pit_ticks / 50;
        if (t != last_tick) { last_tick = t; tick(); }

        if (fx_open >= 0) { int s = fx_open; fx_open = -1; fx_zoom(s, 1); }
        int painted = dirty;
        if (painted) render();
        if (moved || painted) gfx_cursor(mx, my, cursor_shape());
        // ps/2 interrupts wake hlt; usb is polled, so with a usb mouse keep looping or it only moves every 10 ms tick
        web_poll();                                   // a page loading in the background
        games_poll();                                 // the snake moves on a timer
        int progs = wm_prog_poll();                   // running programs get their turn
        int serving = net_serve();                    // the phone remote, if `remote` is on
        int thumbs = photos_poll();                   // photos: one more thumbnail
        if (!moved && !painted && !usb_has_mouse() && !web_loading && !progs && !serving && !thumbs) __asm__ volatile("hlt");
    }

    for (int t = 0; t < PROG_MAX; t++)      // leaving the desktop ends the programs running in it
        if (t_term[t] >= 0) { char buf[160]; prog_kill(t); prog_result(t, buf); t_term[t] = t_app[t] = -1; }
    prog_gui = 0;
    pref_w = gfx_w;                         // the next `wm` starts at the size we leave at
    pref_h = gfx_h;
    remote_frame = 0;
    input_close();
    gfx_close();
    print_hook = (void*)0;
    cursor_enable(1);
    kbd_reset_state();
    clear_screen();
}
