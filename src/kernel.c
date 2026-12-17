#include "io.h"
#include "kernel.h"
#include "prog.h"
#include "input.h"

#include "mbr_boot_blob.h"

// Marks the bounds of the kernel's own loadable (non-bss) image in memory,
// provided by linker.ld. installtod reads directly from this live range to
// get a byte-perfect raw copy of the currently running kernel -- no need to
// embed a second copy of the kernel at build time, since we can just read
// ourselves out of RAM.
extern uint8_t _kernel_image_start[];
extern uint8_t _kernel_image_end[];

// Real kernel entry point (boot.s). The raw image blob installtod writes
// to disk begins with the Multiboot header, NOT _start (see linker.ld),
// so installtod has to tell the boot sector where _start actually is.
extern void _start(void);

// --- Memory: files and their contents ---
// one block of ram, sized at boot to the pc (heap_init: a quarter of the free ram), handed out
// first-fit from a list of free pieces kept in address order, so freed neighbours merge again.
// every piece starts with its size. running out returns 0: callers say "out of memory", never panic.
void panic(const char* msg); // defined further down, once the screen driver exists

static uint8_t heap_boot[4u << 20] __attribute__((aligned(16)));   // until heap_init (and if ram is tiny)
static uint8_t* heap;
uint32_t heap_size, heap_offset, vfs_version = 1;
struct hfree { uint32_t size; struct hfree* next; };
static struct hfree* hfree_list;

static void heap_init(uint8_t* base, uint32_t size) {
    heap = base; heap_size = size & ~15u; heap_offset = 0;
    hfree_list = (struct hfree*)heap;
    hfree_list->size = heap_size; hfree_list->next = 0;
}

void* kmalloc(size_t size) {
    if (!heap) heap_init(heap_boot, sizeof heap_boot);
    if (size > 0x7FFFFF00u) return 0;
    uint32_t need = ((uint32_t)size + 16 + 15) & ~15u;   // 16 bytes of header keep the data 16-aligned
    for (struct hfree** pp = &hfree_list; *pp; pp = &(*pp)->next) {
        struct hfree* f = *pp;
        if (f->size < need) continue;
        if (f->size - need >= 64) {                   // split: the rest stays free
            struct hfree* r = (struct hfree*)((uint8_t*)f + need);
            r->size = f->size - need; r->next = f->next;
            *pp = r;
        } else { need = f->size; *pp = f->next; }
        *(uint32_t*)f = need;
        heap_offset += need;
        uint8_t* p = (uint8_t*)f + 16;
        memset(p, 0, need - 16);
        return p;
    }
    return 0;
}

void kfree(void* ptr) {
    if (!ptr) return;
    struct hfree* f = (struct hfree*)((uint8_t*)ptr - 16);
    uint32_t size = *(uint32_t*)f;
    heap_offset -= size;
    f->size = size;
    struct hfree** pp = &hfree_list;
    while (*pp && *pp < f) pp = &(*pp)->next;
    f->next = *pp; *pp = f;
    if (f->next && (uint8_t*)f + f->size == (uint8_t*)f->next) { f->size += f->next->size; f->next = f->next->next; }
    if (pp != &hfree_list) {                          // merge with the piece before (found again from the start)
        for (struct hfree* b = hfree_list; b; b = b->next)
            if (b->next == f && (uint8_t*)b + b->size == (uint8_t*)f) { b->size += f->size; b->next = f->next; break; }
    }
}
static void heap_selftest(void) {                     // a quick check at boot: alloc, free, merge
    void* a = kmalloc(100); void* b = kmalloc(5000); void* c = kmalloc(100);
    kfree(b); kfree(a); kfree(c);
    void* d = kmalloc(5200);                          // fits only if the three merged back into one piece
    if (!a || !b || !c || d != a) panic("heap self-test failed");
    kfree(d);
}

// --- Strings ---
int strcmp(const char* s1, const char* s2) {
    while (*s1 && (*s1 == *s2)) { s1++; s2++; }
    return *(const unsigned char*)s1 - *(const unsigned char*)s2;
}

int strncmp(const char* s1, const char* s2, size_t n) {
    while (n && *s1 && (*s1 == *s2)) { ++s1; ++s2; --n; }
    if (n == 0) return 0;
    return *(const unsigned char*)s1 - *(const unsigned char*)s2;
}

void strcpy(char* dest, const char* src) {
    while ((*dest++ = *src++));
}

size_t strlen(const char* str) {
    size_t len = 0;
    while (str[len]) len++;
    return len;
}

// --- Output redirection ---
// When active, print_char() writes into this buffer instead of the screen.
// This is how `|` pipes and `>` file redirection capture a command's output.
#define REDIR_BUF_SIZE 8192
char redir_buffer[REDIR_BUF_SIZE];
int redir_active = 0;
int redir_pos = 0;

void redir_start() {
    redir_active = 1;
    redir_pos = 0;
    redir_buffer[0] = '\0';
}

void redir_stop() {
    redir_active = 0;
}

// --- VGA Text Mode Driver ---
uint16_t* vga_buffer = (uint16_t*)0xB8000;
// uefi boots have no text mode: vga_buffer then points at con_cells and every
// update_cursor() repaints the changed cells into the framebuffer (gfx_con_draw).
static uint16_t con_cells[80 * 25];
static int fb_console = 0, con_cursor_on = 1;
int term_col = 0;
int term_row = 0;
uint8_t term_color = 0x07;

// When set, print_char() hands every character to this function instead of
// drawing it on the VGA screen. The window manager uses it to route a
// command's output into a terminal window.
void (*print_hook)(char) = (void*)0;

void update_cursor() {
    if (fb_console) { gfx_con_draw(vga_buffer, term_row, term_col, con_cursor_on); return; }
    uint16_t pos = term_row * 80 + term_col;
    outb(0x3D4, 0x0F);
    outb(0x3D5, (uint8_t)(pos & 0xFF));
    outb(0x3D4, 0x0E);
    outb(0x3D5, (uint8_t)((pos >> 8) & 0xFF));
}

// Shows or hides the blinking hardware text cursor.
void cursor_enable(int on) {
    if (fb_console) { con_cursor_on = on; update_cursor(); return; }
    outb(0x3D4, 0x0A);
    outb(0x3D5, on ? 0x0E : 0x20);
    outb(0x3D4, 0x0B);
    outb(0x3D5, 0x0F);
}

void print_char(char c) {
    if (redir_active) {
        if (redir_pos < REDIR_BUF_SIZE - 1) {
            redir_buffer[redir_pos++] = c;
            redir_buffer[redir_pos] = '\0';
        }
        return;
    }
    if (print_hook) { print_hook(c); return; }
    if (c == '\n') {
        term_col = 0;
        term_row++;
    } else if (c == '\b') {
        if (term_col > 0) {
            term_col--;
            vga_buffer[term_row * 80 + term_col] = (uint16_t) ' ' | (uint16_t) term_color << 8;
        }
    } else {
        vga_buffer[term_row * 80 + term_col] = (uint16_t) c | (uint16_t) term_color << 8;
        term_col++;
        if (term_col >= 80) {
            term_col = 0;
            term_row++;
        }
    }

    if (term_row >= 25) {
        for (int y = 1; y < 25; y++) {
            for (int x = 0; x < 80; x++) {
                vga_buffer[(y - 1) * 80 + x] = vga_buffer[y * 80 + x];
            }
        }
        for (int x = 0; x < 80; x++) {
            vga_buffer[24 * 80 + x] = (uint16_t) ' ' | (uint16_t) term_color << 8;
        }
        term_row = 24;
    }
    update_cursor();
}

void print(const char* str) {
    for (size_t i = 0; str[i] != '\0'; i++) print_char(str[i]);
}

void print_uint(uint32_t n) {
    if (n == 0) { print_char('0'); return; }
    char buf[12];
    int i = 0;
    while (n > 0) {
        buf[i++] = (char)('0' + (n % 10));
        n /= 10;
    }
    while (i > 0) print_char(buf[--i]);
}

// Moves the hardware cursor to an arbitrary row/col without printing.
void goto_rc(int row, int col) {
    term_row = row;
    term_col = col;
    update_cursor();
}

// Computes the row/col reached after printing n characters starting at
// (start_row, start_col), wrapping at 80 columns. Does NOT account for
// screen scrolling mid-line (fine for normal shell-length input).
void advance_rc(int start_row, int start_col, int n, int* out_row, int* out_col) {
    int total = start_col + n;
    *out_row = start_row + total / 80;
    *out_col = total % 80;
}

void clear_screen() {
    for (int y = 0; y < 25; y++) {
        for (int x = 0; x < 80; x++) {
            vga_buffer[y * 80 + x] = (uint16_t) ' ' | (uint16_t) term_color << 8;
        }
    }
    term_col = 0; term_row = 0;
    update_cursor();
}

// --- Kernel Panic ---
// Unrecoverable-error screen. Called directly (e.g. by kmalloc on OOM) or
// via the sudo-gated `panic` shell command for testing.
void panic(const char* msg) {
    __asm__ volatile("cli");
    gfx_close(); // if the gui is up, drop back to the text screen so we can be seen
    redir_active = 0; // never let a panic's output get swallowed by a pipe/redirect
    print_hook = (void*)0; // ...or by a window manager terminal
    cursor_enable(1);

    term_color = 0x4F; // white text on red background
    for (int y = 0; y < 25; y++) {
        for (int x = 0; x < 80; x++) {
            vga_buffer[y * 80 + x] = (uint16_t) ' ' | (uint16_t) term_color << 8;
        }
    }
    term_col = 0; term_row = 0;

    print("\n");
    print("   _._     _,-'\"\"`-._\n");
    print("  (,-.`._,'(       |\\`-/|\n");
    print("      `-.-' \\ )-`( , o o)\n");
    print("            `-    \\`_`\"'-\n");
    print("\n");
    print("  KITTIX KERNEL PANIC\n");
    print("  ");
    print(msg);
    print("\n\n");
    print("  System halted. Please restart Kittix.\n");
    update_cursor();

    while (1) {
        __asm__ volatile("hlt");
    }
}

// --- Keyboard Input Driver (Shift & State Aware) ---
char kbd_map[128] = {                // us; keyboard_set() in input.c changes them
    0,  27, '1', '2', '3', '4', '5', '6', '7', '8', '9', '0', '-', '=', '\b',
    '\t', 'q', 'w', 'e', 'r', 't', 'y', 'u', 'i', 'o', 'p', '[', ']', '\n',
    0,  'a', 's', 'd', 'f', 'g', 'h', 'j', 'k', 'l', ';', '\'', '`',  0,
    '\\', 'z', 'x', 'c', 'v', 'b', 'n', 'm', ',', '.', '/',   0, '*',  0, ' ',
    0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0
};

char kbd_map_shift[128] = {
    0,  27, '!', '@', '#', '$', '%', '^', '&', '*', '(', ')', '_', '+', '\b',
    '\t', 'Q', 'W', 'E', 'R', 'T', 'Y', 'U', 'I', 'O', 'P', '{', '}', '\n',
    0,  'A', 'S', 'D', 'F', 'G', 'H', 'J', 'K', 'L', ':', '\"', '~',  0,
    '|', 'Z', 'X', 'C', 'V', 'B', 'N', 'M', '<', '>', '?',   0, '*',  0, ' ',
    0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0
};

int shift_pressed = 0;
static int altgr = 0;
int caps_lock = 0;                // toggled by whichever keyboard decoder sees the key (shell or wm)
static uint8_t last_scancode = 0;

// Called by the window manager after it hands the keyboard back to the shell.
void kbd_reset_state(void) { last_scancode = 0; altgr = 0; }

// Special key codes (KEY_LEFT etc.) now live in input.h.

// next keyboard byte from the ps/2 port or a usb keyboard, -1 if none
static int kbd_byte(void) {
    int u = input_raw_key();                         // usb first: a stuck ps/2 status bit must not starve it
    if (u >= 0) return u;
    uint8_t st = inb(0x64);
    if (st != 0xFF && (st & 1)) return inb(0x60);   // 0xff: no ps/2 controller at all
    return -1;
}

int get_char_and_handle_shift(uint8_t* out_scancode) {
    while(1) {
        uint8_t scancode = 0;
        // Poll keyboard port
        while (1) {
            int u = input_raw_key();
            if (u >= 0) { scancode = (uint8_t)u; last_scancode = scancode; break; }   // usb: repeats are real, keep them
            uint8_t st = inb(0x64);
            if (st != 0xFF && (st & 1)) {                // 0xff: no ps/2 controller at all
                scancode = inb(0x60);
                if (scancode != last_scancode) {
                    last_scancode = scancode;
                    break;
                }
            }
        }

        // Extended keys (arrows, etc.) send a 0xE0 prefix byte followed
        // by the actual key code in a second byte.
        if (scancode == 0xE0) {
            uint8_t ext = 0;
            while (1) {
                int b = kbd_byte();
                if (b >= 0) {
                    ext = (uint8_t)b;
                    break;
                }
            }
            last_scancode = ext;
            if (out_scancode) *out_scancode = ext;

            if ((ext & 0x7F) == 0x38) altgr = !(ext & 0x80);
            // Ignore key-release events for extended keys
            if (ext & 0x80) continue;

            switch (ext) {
                case 0x4B: return KEY_LEFT;
                case 0x4D: return KEY_RIGHT;
                case 0x48: return KEY_UP;
                case 0x50: return KEY_DOWN;
                default: continue;
            }
        }

        if (out_scancode) *out_scancode = scancode;

        // Handle Left (0x2A) and Right (0x36) Shift logic
        if (scancode == 0x2A || scancode == 0x36) { shift_pressed = 1; continue; }
        if (scancode == 0x3A) { caps_lock = !caps_lock; continue; }
        if (scancode == 0xAA || scancode == 0xB6) { shift_pressed = 0; continue; }

        // Ignore other key releases (bit 7 set)
        if (scancode & 0x80) continue;

        char c = altgr && kbd_has_altgr ? kbd_map_altgr[scancode] : shift_pressed ? kbd_map_shift[scancode] : kbd_map[scancode];
        if (caps_lock && ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z'))) c ^= 0x20;   // caps flips letters only
        return c;
    }
}

// --- Command History ---
char cmd_history[HISTORY_SIZE][256];
int history_count = 0;

void history_add(const char* cmd) {
    if (cmd[0] == '\0') return;
    if (history_count < HISTORY_SIZE) {
        strcpy(cmd_history[history_count], cmd);
        history_count++;
    } else {
        // Drop oldest, shift everything down
        for (int i = 1; i < HISTORY_SIZE; i++) strcpy(cmd_history[i - 1], cmd_history[i]);
        strcpy(cmd_history[HISTORY_SIZE - 1], cmd);
    }
}

// Redraws the whole line from start_row/start_col and clears any leftover
// characters from a previously longer line, then places the cursor at pos.
void read_line_redraw(int start_row, int start_col, char* buffer, int len, int pos, int* max_len) {
    goto_rc(start_row, start_col);
    for (int i = 0; i < len; i++) print_char(buffer[i]);
    if (*max_len > len) {
        for (int i = len; i < *max_len; i++) print_char(' ');
    }
    if (len > *max_len) *max_len = len;
    int r, c;
    advance_rc(start_row, start_col, pos, &r, &c);
    goto_rc(r, c);
}

void read_line(char* buffer) {
    int len = 0;
    int pos = 0;
    int max_len = 0;
    int hist_idx = history_count; // one past the newest = "currently typing" slot
    buffer[0] = '\0';

    int start_row = term_row;
    int start_col = term_col;

    while (1) {
        uint8_t scancode;
        int c = get_char_and_handle_shift(&scancode);

        if (c == KEY_LEFT) {
            if (pos > 0) {
                pos--;
                int r, cl;
                advance_rc(start_row, start_col, pos, &r, &cl);
                goto_rc(r, cl);
            }
            continue;
        }

        if (c == KEY_RIGHT) {
            if (pos < len) {
                pos++;
                int r, cl;
                advance_rc(start_row, start_col, pos, &r, &cl);
                goto_rc(r, cl);
            }
            continue;
        }

        if (c == KEY_UP) {
            if (hist_idx > 0) {
                hist_idx--;
                strcpy(buffer, cmd_history[hist_idx]);
                len = strlen(buffer);
                pos = len;
                read_line_redraw(start_row, start_col, buffer, len, pos, &max_len);
            }
            continue;
        }

        if (c == KEY_DOWN) {
            if (hist_idx < history_count) {
                hist_idx++;
                if (hist_idx == history_count) {
                    buffer[0] = '\0';
                } else {
                    strcpy(buffer, cmd_history[hist_idx]);
                }
                len = strlen(buffer);
                pos = len;
                read_line_redraw(start_row, start_col, buffer, len, pos, &max_len);
            }
            continue;
        }

        if (c != 0 && scancode != 0x01) { // Ignore ESC in regular shell
            if (c == '\n') {
                buffer[len] = '\0';
                print("\n");
                history_add(buffer);
                return;
            } else if (c == '\b') {
                if (pos > 0) {
                    for (int i = pos - 1; i < len - 1; i++) buffer[i] = buffer[i + 1];
                    len--;
                    pos--;
                    buffer[len] = '\0';
                    read_line_redraw(start_row, start_col, buffer, len, pos, &max_len);
                }
            } else if (len < 254) {
                for (int i = len; i > pos; i--) buffer[i] = buffer[i - 1];
                buffer[pos] = (char)c;
                len++;
                pos++;
                buffer[len] = '\0';
                read_line_redraw(start_row, start_col, buffer, len, pos, &max_len);
            }
        }
    }
}

// --- Unified VFS (Virtual Filesystem) ---
// 16KB per file. With a 500MB heap and ~16.4KB per FSNode (data + metadata),
// that's room for roughly 30,000 files/dirs. Tune this if you'd rather have
// fewer, bigger files or many more small ones.

struct FSNode* root_dir;
struct FSNode* current_dir;
extern int user_count;
int vfs_can_write(const struct FSNode* n);
struct FSNode* user_home(int idx);

static char vfs_empty[1];                             // what every empty file's data points at

// makes room for len bytes (and the 0 after them), keeping what is there. 0 = out of memory
int vfs_reserve(struct FSNode* n, uint32_t len) {
    vfs_version++;
    if (len < n->cap) return 1;
    if (len > 0x3FFFFFFFu) return 0;
    uint32_t cap = n->cap * 2 > len + 1 ? n->cap * 2 : len + 1;
    if (cap < 64) cap = 64;
    char* d = (char*)kmalloc(cap);
    if (!d && cap > len + 1) d = (char*)kmalloc(cap = len + 1);   // no room to double: just enough
    if (!d) return 0;
    memcpy(d, n->data, n->cap ? n->cap : 1);
    if (n->cap) kfree(n->data);
    n->data = d; n->cap = cap;
    return 1;
}
// replaces a file's contents. a zero byte inside makes it binary (size = len), else it is text (size 0)
int vfs_write(struct FSNode* n, const void* src, uint32_t len) {
    if (!vfs_reserve(n, len)) return 0;
    memmove(n->data, src, len);
    n->data[len] = '\0';
    n->size = strlen(n->data) < len ? len : 0;
    return 1;
}
static void vfs_drop_data(struct FSNode* n) {
    vfs_version++;
    if (n->cap) kfree(n->data);
    n->data = vfs_empty; n->cap = 0; n->size = 0;
}

void vfs_init() {
    root_dir = (struct FSNode*)kmalloc(sizeof(struct FSNode));
    root_dir->data = vfs_empty;
    strcpy(root_dir->name, "/");
    root_dir->is_dir = 1;
    root_dir->parent = root_dir;
    current_dir = root_dir;
}

// Deleted nodes go on a free list instead of being forgotten: the heap is a bump
// allocator (nothing is ever returned to it) and a node is 16 KB, so without
// this a few dozen create/delete cycles would exhaust it.
static struct FSNode* free_nodes = (void*)0;

static struct FSNode* node_alloc(void) {
    if (free_nodes != (void*)0) {
        struct FSNode* n = free_nodes;
        free_nodes = n->next_sibling;
        uint32_t gen = n->gen;               // the generation survives reuse
        memset(n, 0, sizeof(struct FSNode));
        n->gen = gen;
        n->data = vfs_empty;
        return n;
    }
    struct FSNode* n = (struct FSNode*)kmalloc(sizeof(struct FSNode));
    if (n) n->data = vfs_empty;
    return n;
}

static void node_free_tree(struct FSNode* n) {
    struct FSNode* c = n->first_child;
    while (c != (void*)0) {
        struct FSNode* next = c->next_sibling;
        node_free_tree(c);
        c = next;
    }
    n->first_child = (void*)0;
    vfs_drop_data(n);
    n->gen++;
    n->next_sibling = free_nodes;
    free_nodes = n;
}

static void node_link(struct FSNode* parent, struct FSNode* n) {
    vfs_version++;
    n->parent = parent;
    n->next_sibling = (void*)0;
    if (parent->first_child == (void*)0) {
        parent->first_child = n;
    } else {
        struct FSNode* sibling = parent->first_child;
        while (sibling->next_sibling != (void*)0) sibling = sibling->next_sibling;
        sibling->next_sibling = n;
    }
}

static void node_unlink(struct FSNode* n) {
    vfs_version++;
    struct FSNode* p = n->parent;
    if (p->first_child == n) {
        p->first_child = n->next_sibling;
        return;
    }
    for (struct FSNode* c = p->first_child; c != (void*)0; c = c->next_sibling) {
        if (c->next_sibling == n) { c->next_sibling = n->next_sibling; return; }
    }
}

// ---------------------------------------------------------------------------
// paths, permissions and the standard directory tree
// ---------------------------------------------------------------------------
// every shell command and the file manager go through these. a path is
// absolute (/etc/motd), relative (docs/a.txt, ../x), or starts with ~ (your home).

struct FSNode* vfs_mk_child(struct FSNode* parent, const char* name, int is_dir) {
    struct FSNode* n = node_alloc();
    if (!n) return (void*)0;
    strcpy(n->name, name);
    n->is_dir = is_dir;
    node_link(parent, n);
    return n;
}

void vfs_clear(void) {
    while (root_dir->first_child != (void*)0) {
        struct FSNode* c = root_dir->first_child;
        node_unlink(c);
        node_free_tree(c);
    }
    current_dir = root_dir;
}

static struct FSNode* child_named(struct FSNode* d, const char* name) {
    for (struct FSNode* c = d->first_child; c != (void*)0; c = c->next_sibling)
        if (strcmp(c->name, name) == 0) return c;
    return (void*)0;
}

// walks a path; NULL if any part is missing or a file is used as a directory
struct FSNode* vfs_lookup(const char* path) {
    struct FSNode* cur;
    if (path[0] == '/') cur = root_dir;
    else if (path[0] == '~' && (path[1] == '\0' || path[1] == '/')) { cur = user_home(current_user); path++; }
    else cur = current_dir;
    char comp[32];
    while (*path) {
        while (*path == '/') path++;
        if (!*path) break;
        int n = 0;
        while (path[n] && path[n] != '/') { if (n < 31) comp[n] = path[n]; n++; }
        if (n > 31) return (void*)0;
        comp[n] = '\0';
        path += n;
        if (strcmp(comp, ".") == 0) continue;
        if (strcmp(comp, "..") == 0) { cur = cur->parent; continue; }
        if (!cur->is_dir) return (void*)0;
        cur = child_named(cur, comp);
        if (!cur) return (void*)0;
    }
    return cur;
}

struct FSNode* find_node(const char* name) {
    if (name[0] == '\0') return (void*)0;
    return vfs_lookup(name);
}

// splits "a/b/c" into the directory node "a/b" and the leaf name "c"
static int resolve_parent(const char* path, struct FSNode** parent, char* leaf) {
    char buf[96];
    int n = (int)strlen(path);
    if (n == 0 || n >= 95) return 0;
    strcpy(buf, path);
    while (n > 0 && buf[n - 1] == '/') buf[--n] = '\0';
    if (n == 0) return 0;
    int slash = -1;
    for (int i = 0; i < n; i++) if (buf[i] == '/') slash = i;
    const char* name;
    if (slash < 0) { *parent = current_dir; name = buf; }
    else {
        name = buf + slash + 1;
        if (slash == 0) *parent = root_dir;
        else { buf[slash] = '\0'; *parent = vfs_lookup(buf); }
    }
    if (!*parent || !(*parent)->is_dir) return 0;
    if (name[0] == '\0' || strcmp(name, ".") == 0 || strcmp(name, "..") == 0 || strlen(name) > 31) return 0;
    strcpy(leaf, name);
    return 1;
}

// mkdir -p: creates every missing directory on the way (check = obey permissions)
struct FSNode* ensure_path(const char* path, int check) {
    struct FSNode* cur = (path[0] == '/') ? root_dir : current_dir;
    char comp[32];
    while (*path) {
        while (*path == '/') path++;
        if (!*path) break;
        int n = 0;
        while (path[n] && path[n] != '/') { if (n < 31) comp[n] = path[n]; n++; }
        if (n > 31) return (void*)0;
        comp[n] = '\0';
        path += n;
        if (strcmp(comp, ".") == 0) continue;
        if (strcmp(comp, "..") == 0) { cur = cur->parent; continue; }
        struct FSNode* c = child_named(cur, comp);
        if (!c) {
            if (check && !vfs_can_write(cur)) return (void*)0;
            c = vfs_mk_child(cur, comp, 1);
            if (!c) return (void*)0;
        }
        if (!c->is_dir) return (void*)0;
        cur = c;
    }
    return cur;
}

// the home directory of user idx: /root for root, /home/<name> for everyone else
struct FSNode* user_home(int idx) {
    char path[64];
    if (strcmp(users[idx].name, "root") == 0) strcpy(path, "/root");
    else { strcpy(path, "/home/"); strcpy(path + 6, users[idx].name); }
    struct FSNode* n = ensure_path(path, 0);
    if (!n) return root_dir;
    n->sys = 1;
    return n;
}

// superusers may change anything; everyone else only inside their home and /tmp
int vfs_can_write(const struct FSNode* n) {
    if (users[current_user].is_superuser) return 1;
    const struct FSNode* home = user_home(current_user);
    const struct FSNode* tmp = vfs_lookup("/tmp");
    for (int i = 0; i < 64 && n != (void*)0; i++) {
        if (n == home || n == tmp) return 1;
        if (n == root_dir) break;
        n = n->parent;
    }
    return 0;
}

int vfs_can_delete(const struct FSNode* n) {
    return n != root_dir && !n->sys && vfs_can_write(n->parent);
}

// "~" in the prompt when you are home, "/" at the root
const char* vfs_prompt_name(void) {
    if (current_dir == root_dir) return "/";
    if (current_dir == user_home(current_user)) return "~";
    return current_dir->name;
}

// NULL if the name is taken or you may not write there
struct FSNode* vfs_create(struct FSNode* parent, const char* name, int is_dir) {
    if (!vfs_can_write(parent)) return (void*)0;
    if (child_named(parent, name)) return (void*)0;
    return vfs_mk_child(parent, name, is_dir);
}

int vfs_delete(struct FSNode* n) {
    if (!vfs_can_delete(n)) return 0;
    node_unlink(n);
    node_free_tree(n);
    return 1;
}

static int is_inside(const struct FSNode* n, const struct FSNode* anc) {
    for (int i = 0; i < 64 && n != (void*)0; i++) {
        if (n == anc) return 1;
        if (n == root_dir) return 0;
        n = n->parent;
    }
    return 0;
}

// shared by mkdir/touch/cp: make `path` as a new file or dir, printing why not
static struct FSNode* create_at(const char* cmd, const char* path, int is_dir) {
    struct FSNode* parent; char leaf[32];
    if (!resolve_parent(path, &parent, leaf)) {
        print(cmd); print(": no such directory (or bad name)\n"); return (void*)0;
    }
    if (child_named(parent, leaf)) {
        print(cmd); print(": item already exists\n"); return (void*)0;
    }
    if (!vfs_can_write(parent)) {
        print(cmd); print(": permission denied\n"); return (void*)0;
    }
    struct FSNode* n = vfs_mk_child(parent, leaf, is_dir);
    if (!n) { print(cmd); print(": out of memory\n"); }
    return n;
}

void vfs_mkdir(const char* name) {
    if (strncmp(name, "-p ", 3) == 0) {
        name += 3;
        while (*name == ' ') name++;
        if (!ensure_path(name, 1)) print("mkdir: cannot create that path\n");
        return;
    }
    create_at("mkdir", name, 1);
}

void vfs_touch(const char* name) {
    if (name[0] == '\0') return;
    struct FSNode* e = vfs_lookup(name);
    if (e != (void*)0) return;
    create_at("touch", name, 0);
}

static void ls_dir(struct FSNode* d) {
    struct FSNode* child;
    for (child = d->first_child; child != (void*)0; child = child->next_sibling)
        if (child->is_dir) { print(child->name); print("/\n"); }
    for (child = d->first_child; child != (void*)0; child = child->next_sibling)
        if (!child->is_dir) {
            print(child->name); print(" (");
            print_uint((uint32_t)strlen(child->data)); print(")\n");
        }
}

void vfs_ls(const char* path) {
    struct FSNode* d = current_dir;
    if (path[0] != '\0') {
        d = vfs_lookup(path);
        if (!d) { print("ls: no such file or directory\n"); return; }
        if (!d->is_dir) { print(d->name); print("\n"); return; }
    }
    ls_dir(d);
}

void vfs_rm(const char* name) {
    struct FSNode* n = name[0] ? vfs_lookup(name) : (void*)0;
    if (!n) { print("rm: no such file or directory\n"); return; }
    if (n == root_dir || n->sys) { print("rm: cannot remove a system directory\n"); return; }
    if (!vfs_can_write(n->parent)) { print("rm: permission denied\n"); return; }
    if (is_inside(current_dir, n)) { print("rm: you are inside it, cd out first\n"); return; }
    char nm[32]; strcpy(nm, n->name);
    vfs_delete(n);
    print("removed: "); print(nm); print("\n");
}

void vfs_cd(const char* name) {
    struct FSNode* t = name[0] ? vfs_lookup(name) : user_home(current_user);
    if (t != (void*)0 && t->is_dir) current_dir = t;
    else print("cd: no such directory\n");
}

void vfs_cat(const char* name) {
    struct FSNode* target = find_node(name);
    if (target != (void*)0 && !target->is_dir) {
        print(target->data);
        print("\n");
    } else {
        print("cat: file not found\n");
    }
}

static int tree_dirs, tree_files;
static void tree_walk(struct FSNode* d, char* prefix, int plen, int depth) {
    for (struct FSNode* c = d->first_child; c != (void*)0; c = c->next_sibling) {
        int last = (c->next_sibling == (void*)0);
        print(prefix); print(last ? "`-- " : "|-- "); print(c->name);
        if (c->is_dir) { print("/"); tree_dirs++; } else tree_files++;
        print("\n");
        if (c->is_dir && depth < 12) {
            strcpy(prefix + plen, last ? "    " : "|   ");
            tree_walk(c, prefix, plen + 4, depth + 1);
            prefix[plen] = '\0';
        }
    }
}

void vfs_tree(const char* path) {
    struct FSNode* d = path[0] ? vfs_lookup(path) : current_dir;
    if (!d || !d->is_dir) { print("tree: no such directory\n"); return; }
    char prefix[64]; prefix[0] = '\0';
    tree_dirs = tree_files = 0;
    print(d == root_dir ? "/" : d->name); print("\n");
    tree_walk(d, prefix, 0, 0);
    print_uint((uint32_t)tree_dirs); print(" directories, ");
    print_uint((uint32_t)tree_files); print(" files\n");
}

// splits "a b" into two args; returns 0 unless exactly two were given
static int two_args(const char* args, char* a, char* b) {
    int i = 0, n = 0;
    while (args[i] == ' ') i++;
    while (args[i] && args[i] != ' ' && n < 95) a[n++] = args[i++];
    a[n] = '\0';
    while (args[i] == ' ') i++;
    n = 0;
    while (args[i] && args[i] != ' ' && n < 95) b[n++] = args[i++];
    b[n] = '\0';
    while (args[i] == ' ') i++;
    return a[0] && b[0] && args[i] == '\0';
}

// where would `dst` end up: into an existing directory (keeping src's name) or as a new name
static int dest_for(const char* cmd, const char* dst, const char* srcname, struct FSNode** parent, char* leaf) {
    struct FSNode* d = vfs_lookup(dst);
    if (d != (void*)0 && d->is_dir) { *parent = d; strcpy(leaf, srcname); }
    else if (!resolve_parent(dst, parent, leaf)) { print(cmd); print(": bad destination\n"); return 0; }
    if (child_named(*parent, leaf)) { print(cmd); print(": destination already exists\n"); return 0; }
    if (!vfs_can_write(*parent)) { print(cmd); print(": permission denied\n"); return 0; }
    return 1;
}

// n and everything in it becomes `leaf` in folder `to`. 0 = done, else what went wrong
const char* vfs_move_to(struct FSNode* n, struct FSNode* to, const char* leaf) {
    if (n == root_dir || n->sys) return "cannot move a system directory";
    if (!vfs_can_delete(n) || !vfs_can_write(to)) return "permission denied";
    if (n->is_dir && is_inside(to, n)) return "cannot move a folder into itself";
    if (child_named(to, leaf)) return "destination already exists";
    node_unlink(n);
    strcpy(n->name, leaf);
    node_link(to, n);
    return 0;
}

static int copy_tree(const struct FSNode* n, struct FSNode* to, const char* leaf) {
    struct FSNode* c = vfs_mk_child(to, leaf, n->is_dir);
    if (!c) return 0;
    if (!n->is_dir) return vfs_write(c, n->data, n->size ? n->size : (uint32_t)strlen(n->data));
    for (const struct FSNode* k = n->first_child; k; k = k->next_sibling) if (!copy_tree(k, c, k->name)) return 0;
    return 1;
}
const char* vfs_copy_to(struct FSNode* n, struct FSNode* to, const char* leaf) {
    if (!vfs_can_write(to)) return "permission denied";
    if (n->is_dir && is_inside(to, n)) return "cannot copy a folder into itself";
    if (child_named(to, leaf)) return "destination already exists";
    if (copy_tree(n, to, leaf)) return 0;
    struct FSNode* half = child_named(to, leaf);      // out of memory on the way: nothing half copied stays
    if (half) vfs_delete(half);
    return "out of memory";
}

static void mv_cp(const char* cmd, const char* args, const char* (*act)(struct FSNode*, struct FSNode*, const char*)) {
    char a[96], b[96], leaf[32];
    if (!two_args(args, a, b)) { print("usage: "); print(cmd); print(" <from> <to>\n"); return; }
    struct FSNode *n = vfs_lookup(a), *parent;
    if (!n) { print(cmd); print(": no such file or directory\n"); return; }
    if (!dest_for(cmd, b, n->name, &parent, leaf)) return;
    const char* err = act(n, parent, leaf);
    if (err) { print(cmd); print(": "); print(err); print("\n"); }
}
void vfs_mv(const char* args) { mv_cp("mv", args, vfs_move_to); }
void vfs_cp(const char* args) { mv_cp("cp", args, vfs_copy_to); }

// --- the standard tree, built at boot ---
static void sys_dir(const char* path) {
    struct FSNode* d = ensure_path(path, 0);
    if (d) d->sys = 1;
}

static void put_file(const char* dir, const char* name, const char* text) {
    struct FSNode* d = ensure_path(dir, 0);
    if (!d) return;
    struct FSNode* f = child_named(d, name);
    if (!f) f = vfs_mk_child(d, name, 0);
    if (f) vfs_write(f, text, (uint32_t)strlen(text));
}

// the programs built from programs/*.c (src/programs_blob.c): fresh copies into /bin at every boot
struct prog_blob { const char* name; const unsigned char* data; unsigned len; };
extern const struct prog_blob programs_blob[], samples_blob[];
void install_programs(void) {
    struct FSNode* s = ensure_path("/src", 0);        // example c sources for cc: only added when missing,
    for (int i = 0; s && samples_blob[i].name; i++) { // so your edits stay
        if (child_named(s, samples_blob[i].name)) continue;
        struct FSNode* f = vfs_mk_child(s, samples_blob[i].name, 0);
        if (f) vfs_write(f, samples_blob[i].data, samples_blob[i].len);
    }
    struct FSNode* d = ensure_path("/bin", 0);
    if (!d) return;
    d->sys = 1;
    for (struct FSNode* c = d->first_child; c; ) {   // programs that are no longer built in (moved to packages)
        struct FSNode* next = c->next_sibling;
        int known = !strcmp(c->name, "README");
        for (int i = 0; !known && programs_blob[i].name; i++) known = !strcmp(c->name, programs_blob[i].name);
        if (!known && !c->is_dir) { node_unlink(c); node_free_tree(c); }
        c = next;
    }
    for (int i = 0; programs_blob[i].name; i++) {
        struct FSNode* f = child_named(d, programs_blob[i].name);
        if (!f) f = vfs_mk_child(d, programs_blob[i].name, 0);
        if (!f || !vfs_write(f, programs_blob[i].data, programs_blob[i].len)) continue;
        f->size = programs_blob[i].len;
    }
    // /bin is the system's own programs, replaced every boot. software you install (pkg) goes to
    // /usr/bin, which boot never touches; a command is looked for in /bin first, then /usr/bin
    struct FSNode* u = ensure_path("/usr/bin", 0);
    if (u) u->sys = 1;
}

static void u32_str(char* out, uint32_t v) {
    char t[12]; int n = 0;
    if (v == 0) t[n++] = '0';
    while (v) { t[n++] = (char)('0' + v % 10); v /= 10; }
    for (int i = 0; i < n; i++) out[i] = t[n - 1 - i];
    out[n] = '\0';
}

// /etc/passwd is rebuilt from the user table (never contains passwords)
void fs_sync_etc(void) {
    struct FSNode* d = ensure_path("/etc", 0);
    if (!d) return;
    struct FSNode* f = child_named(d, "passwd");
    if (!f) f = vfs_mk_child(d, "passwd", 0);
    if (!f) return;
    int o = 0;
    if (!vfs_reserve(f, (uint32_t)user_count * 128 + 1)) return;   // a line is at most ~100 bytes
    for (int i = 0; i < user_count; i++) {
        if (!users[i].used) continue;
        char num[12]; u32_str(num, (uint32_t)i);
        const char* parts[] = { users[i].name, ":x:", num, ":", strcmp(users[i].name, "root") == 0 ? "/root" : "/home/", "", ":", users[i].is_superuser ? "superuser" : "user", "\n" };
        for (int p = 0; p < 9; p++) {
            const char* s = parts[p];
            if (p == 5) { if (strcmp(users[i].name, "root") == 0) continue; s = users[i].name; }
            while (*s) f->data[o++] = *s++;
        }
    }
    f->data[o] = '\0';
    f->size = 0;
}

// builds the standard tree. defaults = 0 after kfs_mount() loaded the user's own files:
// then only what is rebuilt every boot is added (system dirs, /dev, /tmp, homes, /etc/passwd).
void fs_populate(int defaults) {
    static const char* const dirs[] = {
        "/bin", "/boot", "/dev", "/etc", "/home", "/mnt", "/root", "/sbin", "/tmp",
        "/usr", "/usr/bin", "/usr/share", "/var", "/var/log", "/var/tmp"
    };
    for (int i = 0; i < (int)(sizeof dirs / sizeof dirs[0]); i++) sys_dir(dirs[i]);

    put_file("/tmp", "README", "anyone may create files here; it is not kept across reboots.\n");
    if (defaults) {
    put_file("/etc", "hostname", "kittix\n");
    put_file("/etc", "os-release", "NAME=Kittix\nID=kittix\nPRETTY_NAME=\"Kittix\"\n");
    put_file("/etc", "motd", "welcome to kittix. try 'tree /' to look around, 'help' for commands.\n");
    put_file("/etc", "issue", "Kittix\n");
    put_file("/bin", "README", "commands are built into the kernel: run 'help -C' to list them.\n");
    put_file("/var/log", "boot.log", "kittix booted\n");
    put_file("/root", "README", "this is root's home directory.\n");
    }

    // one file per detected disk, describing it
    for (int i = 0; i < disk_count; i++) {
        char t[160]; int o = 0;
        const char* m = disks[i].model[0] ? disks[i].model : "(unknown model)";
        while (*m && o < 100) t[o++] = *m++;
        t[o++] = '\n';
        char num[12]; u32_str(num, disks[i].blocks / 256);
        for (const char* s = num; *s; s++) t[o++] = *s;
        const char* mb = " MB\n";
        while (*mb) t[o++] = *mb++;
        t[o] = '\0';
        put_file("/dev", disks[i].name, t);
    }

    for (int i = 0; i < user_count; i++) if (users[i].used) user_home(i);
    fs_sync_etc();
}

void vfs_pwd() {
    struct FSNode* path_stack[16];
    int count = 0;
    struct FSNode* curr = current_dir;

    while (curr != root_dir && count < 16) {
        path_stack[count++] = curr;
        curr = curr->parent;
    }

    print("/");
    for (int i = count - 1; i >= 0; i--) {
        print(path_stack[i]->name);
        if (i > 0) print("/");
    }
    print("\n");
}

// --- Users & Permissions ---
struct User users[MAX_USERS];
int user_count = 0;
int current_user = 0;

int user_find(const char* name) {
    for (int i = 0; i < user_count; i++) {
        if (users[i].used && strcmp(users[i].name, name) == 0) return i;
    }
    return -1;
}

// Returns the new user's index, or -1 on failure (name taken / table full).
int user_add(const char* name, int is_superuser) {
    if (name[0] == '\0') return -1;
    if (user_find(name) != -1) {
        print("useradd: user already exists\n");
        return -1;
    }
    if (user_count >= MAX_USERS) {
        print("useradd: max users reached\n");
        return -1;
    }
    strcpy(users[user_count].name, name);
    users[user_count].is_superuser = is_superuser;
    users[user_count].used = 1;
    user_count++;
    return user_count - 1;
}

// users[].password holds hex(sha256(name ":" password)), cut to 30 digits: the user table
// is saved to disk, so the passwords themselves are never kept anywhere.
static void pw_hash(const char* name, const char* pw, char out[32]) {
    char in[96];
    int n = 0;
    while (*name && n < 32) in[n++] = *name++;
    in[n++] = ':';
    while (*pw && n < 95) in[n++] = *pw++;
    uint8_t h[32];
    sha256(in, (uint32_t)n, h);
    for (int i = 0; i < 15; i++) {
        out[2 * i] = "0123456789abcdef"[h[i] >> 4];
        out[2 * i + 1] = "0123456789abcdef"[h[i] & 15];
    }
    out[30] = '\0';
}

void pw_set(int idx, const char* pw) { pw_hash(users[idx].name, pw, users[idx].password); }

int pw_check(int idx, const char* pw) {
    char h[32];
    pw_hash(users[idx].name, pw, h);
    return strcmp(h, users[idx].password) == 0;
}

void users_init() {
    uint8_t h[32];
    sha256("abc", 3, h);                // fips 180-4 test vector: ba7816bf...15ad
    if (h[0] != 0xba || h[1] != 0x78 || h[30] != 0x15 || h[31] != 0xad) panic("sha256 self-test failed");
    int idx = user_add("root", 1); // boots in as a superuser by default
    pw_set(idx, "root");
    current_user = idx;
}

// --- ATA PIO Disk Driver ---
// Phase 1: detection/enumeration only. Nothing in this section writes to a
// disk. GPT partitioning, FAT32 formatting, and Limine deployment are later
// phases built on top of this once the detection layer is confirmed working.
#define ATA_PRIMARY_IO     0x1F0
#define ATA_SECONDARY_IO   0x170

struct AtaDevice ata_devices[MAX_ATA_DEVICES];
int ata_device_count = 0;

// Sends IDENTIFY DEVICE and fills `out` if a real ATA (non-ATAPI) drive answers.
// Returns 1 on success, 0 if no drive / not an ATA hard disk.
int ata_identify(int bus, int drive, struct AtaDevice* out) {
    uint16_t io = (bus == 0) ? ATA_PRIMARY_IO : ATA_SECONDARY_IO;

    outb(io + 6, (uint8_t)(0xA0 | (drive << 4)));
    io_wait();
    outb(io + 2, 0);
    outb(io + 3, 0);
    outb(io + 4, 0);
    outb(io + 5, 0);
    outb(io + 7, 0xEC); // IDENTIFY DEVICE
    io_wait();

    uint8_t status = inb(io + 7);
    if (status == 0) return 0; // no drive on this bus/position at all

    int timeout = 100000;
    while ((inb(io + 7) & 0x80) && timeout > 0) timeout--; // wait for BSY to clear
    if (timeout <= 0) return 0;

    // ATAPI (CD-ROM) drives leave a signature here instead of zero.
    if (inb(io + 4) != 0 || inb(io + 5) != 0) return 0;

    timeout = 100000;
    int ready = 0;
    while (timeout > 0) {
        status = inb(io + 7);
        if (status & 0x01) return 0; // ERR
        if (status & 0x08) { ready = 1; break; } // DRQ: data ready to read
        timeout--;
    }
    if (!ready) return 0;

    uint16_t data[256];
    for (int i = 0; i < 256; i++) data[i] = inw(io);

    int mi = 0;
    for (int w = 27; w <= 46; w++) { // model string, words 27-46, byte-swapped
        out->model[mi++] = (char)(data[w] >> 8);
        out->model[mi++] = (char)(data[w] & 0xFF);
    }
    out->model[40] = '\0';
    for (int i = 39; i >= 0 && out->model[i] == ' '; i--) out->model[i] = '\0';

    out->sectors = ((uint32_t)data[61] << 16) | data[60]; // LBA28 total sectors
    out->present = 1;
    out->bus = bus;
    out->drive = drive;
    return 1;
}

void ata_scan() {
    ata_device_count = 0;
    for (int b = 0; b < 2; b++) {
        for (int d = 0; d < 2; d++) {
            if (ata_device_count >= MAX_ATA_DEVICES) return;
            struct AtaDevice dev;
            dev.present = 0;
            if (ata_identify(b, d, &dev)) {
                strcpy(dev.name, b == 0 ? "ata0-" : "ata1-");
                strcpy(dev.name + 5, d == 0 ? "master" : "slave");
                ata_devices[ata_device_count] = dev;
                ata_device_count++;
            }
        }
    }
}

int find_ata_device_by_name(const char* name) {
    for (int i = 0; i < ata_device_count; i++) {
        if (strcmp(ata_devices[i].name, name) == 0) return i;
    }
    return -1;
}

void print_ata_device_line(int idx) {
    struct AtaDevice* d = &ata_devices[idx];
    print(d->name);
    print(": ");
    print(d->model[0] != '\0' ? d->model : "(unknown model)");
    print(", ");
    print_uint(d->sectors / 2048); // 512-byte sectors -> MB
    print(" MB\n");
}

// --- ATA PIO: generic single-sector read/write ---
// Phase 2: actual disk writes, used by installtod. Deliberately kept to
// single-sector transfers with full status polling each time -- slower than
// multi-sector PIO, but far simpler to get right and this only ever moves a
// few hundred KB (the kernel image), not bulk data.
uint16_t ata_io_base(int bus) {
    return (bus == 0) ? ATA_PRIMARY_IO : ATA_SECONDARY_IO;
}

// Waits for BSY to clear, then for DRQ (data ready) or ERR. Returns 1 on
// success, 0 on timeout/error.
int ata_poll_drq(uint16_t io) {
    int timeout = 1000000;
    while ((inb(io + 7) & 0x80) && timeout > 0) timeout--; // wait for BSY to clear
    if (timeout <= 0) return 0;

    timeout = 1000000;
    while (timeout > 0) {
        uint8_t status = inb(io + 7);
        if (status & 0x01) return 0; // ERR
        if (status & 0x08) return 1; // DRQ: ready to transfer
        timeout--;
    }
    return 0;
}

void ata_select_lba28(uint16_t io, int drive, uint32_t lba, uint8_t sector_count) {
    outb(io + 6, (uint8_t)(0xE0 | (drive << 4) | ((lba >> 24) & 0x0F)));
    io_wait();
    outb(io + 2, sector_count);
    outb(io + 3, (uint8_t)(lba & 0xFF));
    outb(io + 4, (uint8_t)((lba >> 8) & 0xFF));
    outb(io + 5, (uint8_t)((lba >> 16) & 0xFF));
}

// Waits for the drive to be completely idle (BSY clear) before we touch its
// command/LBA registers. This is the piece the original single-sector I/O
// was missing: a write's data phase finishing (DRQ satisfied) does NOT mean
// the drive is done -- it can still be BSY internally committing that sector
// for a few more cycles. If the next sector's ata_select_lba28() writes new
// LBA/command registers while the drive is still BSY from the previous
// write, the command is silently dropped or corrupted. That race is why
// installtod could write the boot sector and sector 0/1 of the kernel fine
// and then intermittently fail a few sectors in: it's timing-dependent, not
// data-dependent, so it doesn't fail at the same sector every run.
int ata_wait_ready(uint16_t io) {
    int timeout = 1000000;
    while ((inb(io + 7) & 0x80) && timeout > 0) timeout--; // wait for BSY to clear
    return timeout > 0;
}

// Reads one 512-byte sector into buf512. Returns 1 on success, 0 on failure.
int ata_read_sector(int bus, int drive, uint32_t lba, uint8_t* buf512) {
    uint16_t io = ata_io_base(bus);
    if (!ata_wait_ready(io)) return 0; // drive must be idle before we reprogram it
    ata_select_lba28(io, drive, lba, 1);
    outb(io + 7, 0x20); // READ SECTORS
    io_wait();
    if (!ata_poll_drq(io)) return 0;
    uint16_t* p = (uint16_t*)buf512;
    for (int i = 0; i < 256; i++) p[i] = inw(io);
    if (!ata_wait_ready(io)) return 0; // let the command fully retire
    if (inb(io + 7) & 0x01) return 0;  // ERR set after completion
    return 1;
}

// Writes one 512-byte sector from buf512. Returns 1 on success, 0 on failure.
int ata_write_sector(int bus, int drive, uint32_t lba, const uint8_t* buf512) {
    uint16_t io = ata_io_base(bus);
    if (!ata_wait_ready(io)) return 0; // drive must be idle before we reprogram it
    ata_select_lba28(io, drive, lba, 1);
    outb(io + 7, 0x30); // WRITE SECTORS
    io_wait();
    if (!ata_poll_drq(io)) return 0;
    const uint16_t* p = (const uint16_t*)buf512;
    for (int i = 0; i < 256; i++) outw(io, p[i]);
    if (!ata_wait_ready(io)) return 0; // wait for the sector to actually commit
    if (inb(io + 7) & 0x01) return 0;  // ERR set after completion
    return 1;
}

// Forces the drive to commit its write cache to physical media. Call this
// after finishing a batch of writes, not after every single sector.
void ata_flush_cache(int bus, int drive) {
    uint16_t io = ata_io_base(bus);
    outb(io + 6, (uint8_t)(0xE0 | (drive << 4)));
    io_wait();
    outb(io + 7, 0xE7); // FLUSH CACHE
    int timeout = 1000000;
    while ((inb(io + 7) & 0x80) && timeout > 0) timeout--;
}

// Crude, CPU-speed-dependent busy-wait -- kept for installtod's countdown.
// Not used for uptime anymore now that a real PIT tick exists below.
void busy_delay_tick() {
    for (volatile uint32_t i = 0; i < 150000000u; i++) { }
}

// --- Timer (PIT via IRQ0) ---
// Gives us a real, wall-clock-ish uptime instead of a CPU-speed-dependent
// busy loop. irq0_handler (src/boot.s) increments pit_ticks on every timer
// interrupt and is the only IRQ we ever unmask, so nothing else in the
// system needs to know interrupts exist -- the keyboard driver still just
// polls port 0x64 the same way it always did.

volatile uint32_t pit_ticks = 0;

struct idt_entry {
    uint16_t offset_low;
    uint16_t selector;
    uint8_t  zero;
    uint8_t  type_attr;
    uint16_t offset_high;
} __attribute__((packed));

struct idt_ptr {
    uint16_t limit;
    uint32_t base;
} __attribute__((packed));

struct idt_entry idt[256];
struct idt_ptr idtp;

extern void irq0_handler(void); // defined in src/boot.s

void idt_set_gate(int n, uint32_t handler, uint16_t sel, uint8_t flags) {
    idt[n].offset_low  = (uint16_t)(handler & 0xFFFF);
    idt[n].selector    = sel;
    idt[n].zero        = 0;
    idt[n].type_attr   = flags;
    idt[n].offset_high = (uint16_t)((handler >> 16) & 0xFFFF);
}

// The bootloader hands us protected mode but the Multiboot spec deliberately
// leaves the exact GDT selector values undefined, so we read our own live CS
// rather than assuming 0x08 -- using the wrong selector here would fault the
// instant the timer interrupt fired.
uint16_t get_cs() {
    uint16_t cs;
    __asm__ volatile("mov %%cs, %0" : "=r"(cs));
    return cs;
}

void timer_init() {
    for (int i = 0; i < 256; i++) idt_set_gate(i, 0, 0, 0);

    // Remap the 8259 PICs so IRQ0-7 land at interrupt vectors 32-39 instead
    // of colliding with CPU exception vectors 8-15.
    outb(0x20, 0x11); io_wait();
    outb(0xA0, 0x11); io_wait();
    outb(0x21, 0x20); io_wait(); // master PIC -> vector offset 32
    outb(0xA1, 0x28); io_wait(); // slave PIC  -> vector offset 40
    outb(0x21, 0x04); io_wait();
    outb(0xA1, 0x02); io_wait();
    outb(0x21, 0x01); io_wait();
    outb(0xA1, 0x01); io_wait();

    // Mask every IRQ except IRQ0 (timer). In particular IRQ1 (keyboard)
    // stays masked on purpose: the keyboard driver polls the controller
    // directly and was never written to expect an interrupt, so leaving it
    // unmasked with no handler installed would fault the moment a key was
    // pressed.
    outb(0x21, 0xFE);
    outb(0xA1, 0xFF);

    idt_set_gate(32, (uint32_t)irq0_handler, get_cs(), 0x8E);
    idtp.limit = sizeof(idt) - 1;
    idtp.base = (uint32_t)&idt;
    __asm__ volatile("lidt (%0)" : : "r"(&idtp));

    // Program PIT channel 0: mode 3 (square wave), lobyte/hibyte access,
    // divisor chosen for PIT_HZ out of the PIT's fixed 1.193182 MHz input.
    uint16_t divisor = (uint16_t)(1193182 / PIT_HZ);
    outb(0x43, 0x36);
    outb(0x40, (uint8_t)(divisor & 0xFF));
    outb(0x40, (uint8_t)((divisor >> 8) & 0xFF));

    __asm__ volatile("sti");
}

void get_uptime_hms(uint32_t* h, uint32_t* m, uint32_t* s) {
    uint32_t total_seconds = pit_ticks / PIT_HZ;
    *h = total_seconds / 3600;
    *m = (total_seconds % 3600) / 60;
    *s = total_seconds % 60;
}

// --- CPU identification (cpuid brand string) ---
void cpuid(uint32_t leaf, uint32_t* eax, uint32_t* ebx, uint32_t* ecx, uint32_t* edx) {
    __asm__ volatile("cpuid"
                      : "=a"(*eax), "=b"(*ebx), "=c"(*ecx), "=d"(*edx)
                      : "a"(leaf));
}

// Fills out (must be >= 49 bytes) with the CPU's brand string, e.g.
// "QEMU Virtual CPU version 2.5+". Falls back to a generic label if the
// CPU doesn't support the extended brand-string leaves.
void cpu_get_brand(char* out) {
    uint32_t eax, ebx, ecx, edx;
    cpuid(0x80000000, &eax, &ebx, &ecx, &edx);
    if (eax < 0x80000004) {
        strcpy(out, "Unknown CPU (no brand string support)");
        return;
    }

    uint32_t regs[12];
    cpuid(0x80000002, &regs[0], &regs[1], &regs[2],  &regs[3]);
    cpuid(0x80000003, &regs[4], &regs[5], &regs[6],  &regs[7]);
    cpuid(0x80000004, &regs[8], &regs[9], &regs[10], &regs[11]);

    uint8_t* bytes = (uint8_t*)regs;
    for (int i = 0; i < 48; i++) out[i] = (char)bytes[i];
    out[48] = '\0';

    // Trim leading spaces some CPUs pad the string with.
    int start = 0;
    while (out[start] == ' ') start++;
    if (start > 0) {
        int i = 0;
        while (out[start + i] != '\0') { out[i] = out[start + i]; i++; }
        out[i] = '\0';
    }
}

// --- VI WORSENED (viw Editor) ---
void viw_render(struct FSNode* target, int mode) {
    clear_screen();
    print("-- VIW -- ");
    if (mode == 1) print("[INSERT MODE]\n");
    else print("[COMMAND MODE]\n");
    print(target->data);
    // Reserve the bottommost row for command-mode input (':' commands)
    for (int x = 0; x < 80; x++) {
        vga_buffer[24 * 80 + x] = (uint16_t)' ' | (uint16_t)term_color << 8;
    }
}

void vfs_viw(const char* name) {
    struct FSNode* target = find_node(name);
    if (target == (void*)0) {
        vfs_touch(name);
        target = find_node(name);
    }
    if (target == (void*)0 || target->is_dir) {
        print("viw: generic failure\n");
        return;
    }
    if (!vfs_can_write(target)) {
        print("viw: permission denied\n");
        return;
    }

    int mode = 0; // 0 = Command, 1 = Insert
    size_t len = strlen(target->data);
    char cmd_buf[16];
    int cmd_idx = 0;

    viw_render(target, mode);

    while (1) {
        uint8_t scancode;
        int c = get_char_and_handle_shift(&scancode);

        // Toggle modes via ESC
        if (scancode == 0x01) {
            mode = 0;
            cmd_idx = 0;
            viw_render(target, mode);
            continue;
        }

        if (mode == 1) { // Insert Mode
            if (c == '\b') {
                if (len > 0) {
                    target->data[--len] = '\0';
                    viw_render(target, mode);
                }
            } else if (c != 0) {
                if (vfs_reserve(target, (uint32_t)len + 1)) {
                    target->size = 0;
                    target->data[len++] = (char)c;
                    target->data[len] = '\0';
                    viw_render(target, mode);
                }
            }
        } else { // Command Mode
            if (cmd_idx == 0 && c == 'i') {
                mode = 1;
                viw_render(target, mode);
            } else if (c == ':') {
                cmd_idx = 0;
                cmd_buf[cmd_idx++] = ':';
                goto_rc(24, 0);
                print_char(':');
            } else if (cmd_idx > 0 && c != 0) {
                if (c == '\n') {
                    cmd_buf[cmd_idx] = '\0';
                    if (strcmp(cmd_buf, ":q") == 0) { clear_screen(); return; }
                    if (strcmp(cmd_buf, ":w") == 0) { cmd_idx = 0; viw_render(target, mode); }
                    if (strcmp(cmd_buf, ":x") == 0) { clear_screen(); return; }

                    cmd_idx = 0;
                    viw_render(target, mode);
                } else if (c == '\b') {
                    if (cmd_idx > 1) {
                        cmd_idx--;
                        goto_rc(24, cmd_idx);
                        print_char(' ');
                        goto_rc(24, cmd_idx);
                    } else {
                        cmd_idx = 0;
                        viw_render(target, mode);
                    }
                } else if (cmd_idx < 15) {
                    goto_rc(24, cmd_idx);
                    cmd_buf[cmd_idx++] = (char)c;
                    print_char((char)c);
                }
            }
        }
    }
}

// --- Command Table ---
// Every shell command is registered here: its name, a one-line summary (for
// "help -C"), a longer usage description (for "help <command>"), whether it
// requires a superuser running it via sudo, and the function that runs it.
struct Command {
    const char* name;
    const char* short_desc;
    const char* long_help;
    int requires_sudo;
    void (*handler)(const char* args);
};
#define COMMAND_COUNT 36
extern struct Command command_table[COMMAND_COUNT];

// Holds the text piped in from the previous pipeline stage (e.g. `ls | grep foo`).
// NULL when a command is run standalone or as the first stage of a pipeline.
char stdin_holding[REDIR_BUF_SIZE];
char* g_stdin_data = (void*)0;

// --- Thin wrappers so existing VFS functions fit the (const char* args) handler shape ---
void cmd_mkdir(const char* args) { vfs_mkdir(args); }
void cmd_touch(const char* args) { vfs_touch(args); }
void cmd_cd(const char* args)    { vfs_cd(args); }
void cmd_viw(const char* args)   { vfs_viw(args); }
void cmd_rm(const char* args)    { vfs_rm(args); }
void cmd_ls(const char* args)    { vfs_ls(args); }
void cmd_tree(const char* args)  { vfs_tree(args); }
void cmd_mv(const char* args)    { vfs_mv(args); }
void cmd_cp(const char* args)    { vfs_cp(args); }
void cmd_pwd(const char* args)   { (void)args; vfs_pwd(); }

void cmd_cat(const char* args) {
    if (args[0] == '\0') {
        if (g_stdin_data != (void*)0) {
            print(g_stdin_data);
            print("\n");
        } else {
            print("usage: cat <filename>\n");
        }
        return;
    }
    vfs_cat(args);
}

void cmd_echo(const char* args) {
    if (args[0] != '\0') {
        print(args);
        print("\n");
    } else if (g_stdin_data != (void*)0) {
        print(g_stdin_data);
    }
}

void cmd_grep(const char* args) {
    if (g_stdin_data == (void*)0) {
        print("grep: no input piped in (try: <command> | grep <term>)\n");
        return;
    }
    if (args[0] == '\0') {
        print("usage: <command> | grep <term>\n");
        return;
    }
    size_t term_len = strlen(args);
    char linebuf[256];
    int li = 0;
    const char* p = g_stdin_data;
    while (1) {
        char c = *p;
        if (c == '\n' || c == '\0') {
            linebuf[li] = '\0';
            int match = 0;
            for (size_t i = 0; linebuf[i] != '\0' && !match; i++) {
                if (strncmp(&linebuf[i], args, term_len) == 0) match = 1;
            }
            if (match && li > 0) {
                print(linebuf);
                print("\n");
            }
            li = 0;
            if (c == '\0') break;
        } else if (li < 255) {
            linebuf[li++] = c;
        }
        p++;
    }
}

void cmd_wc(const char* args) {
    (void)args;
    if (g_stdin_data == (void*)0) {
        print("wc: no input piped in (try: <command> | wc)\n");
        return;
    }
    uint32_t chars = 0, words = 0, lines = 0;
    int in_word = 0;
    for (const char* p = g_stdin_data; *p; p++) {
        chars++;
        if (*p == '\n') lines++;
        if (*p == ' ' || *p == '\n' || *p == '\t') {
            in_word = 0;
        } else if (!in_word) {
            in_word = 1;
            words++;
        }
    }
    print("lines: "); print_uint(lines);
    print("  words: "); print_uint(words);
    print("  chars: "); print_uint(chars);
    print("\n");
}

// Reads a line of input with each character echoed as '*' instead of shown,
// for password prompts. No history/arrow-key navigation, just type + backspace + Enter.
void read_password(char* buffer) {
    int len = 0;
    buffer[0] = '\0';
    while (1) {
        uint8_t scancode;
        int c = get_char_and_handle_shift(&scancode);
        if (c == '\n') {
            buffer[len] = '\0';
            print("\n");
            return;
        } else if (c == '\b') {
            if (len > 0) {
                len--;
                buffer[len] = '\0';
                print_char('\b');
            }
        } else if (c != 0 && c < 256 && len < 31) {
            buffer[len++] = (char)c;
            buffer[len] = '\0';
            print_char('*');
        }
    }
}

void cmd_useradd(const char* args) {
    if (args[0] == '\0') {
        print("usage: sudo useradd <username> <password>\n");
        return;
    }
    char uname[32];
    int i = 0;
    while (args[i] != '\0' && args[i] != ' ' && i < 31) { uname[i] = args[i]; i++; }
    uname[i] = '\0';
    while (args[i] == ' ') i++;
    const char* pw = args + i;
    if (pw[0] == '\0') {
        print("usage: sudo useradd <username> <password>\n");
        return;
    }
    int idx = user_add(uname, 0);
    if (idx != -1) {
        pw_set(idx, pw);
        user_home(idx);
        fs_sync_etc();
        print("user added: ");
        print(uname);
        print("\n");
    }
}

void cmd_usermod(const char* args) {
    if (strncmp(args, "-s ", 3) == 0 || strncmp(args, "-r ", 3) == 0) {
        int grant = (args[1] == 's');
        int idx = user_find(args + 3);
        if (idx == -1) {
            print("usermod: no such user\n");
            return;
        }
        users[idx].is_superuser = grant;
        fs_sync_etc();
        print(args + 3);
        print(grant ? " is now a superuser\n" : " is no longer a superuser\n");
    } else {
        print("usage: sudo usermod -s <username>   (grant superuser)\n");
        print("       sudo usermod -r <username>   (revoke superuser)\n");
    }
}

void cmd_su(const char* args) {
    if (args[0] == '\0') {
        print("usage: su <username>\n");
        return;
    }
    int idx = user_find(args);
    if (idx == -1) {
        print("su: no such user\n");
        return;
    }
    print("Password: ");
    char pass[32];
    read_password(pass); // echoes '\n' itself
    if (!pw_check(idx, pass)) {
        print("su: Authentication failure\n");
        return;
    }
    current_user = idx;
}

void cmd_passwd(const char* args) {
    (void)args;
    print("New password: ");
    char pass[32];
    read_password(pass); // echoes '\n' itself
    if (pass[0] == '\0') {
        print("passwd: password not changed (empty)\n");
        return;
    }
    pw_set(current_user, pass);
    print("Password updated.\n");
}

void cmd_panic(const char* args) {
    (void)args;
    panic("Manual panic triggered for testing.");
}

// installtod: install Kittix to a physical/virtual disk.
// Phase 1: full safety confirmation flow, no writes yet. Three separate
// warnings, the live device info shown before the point of no return, and a
// 3-second countdown + explicit 'y' confirmation, as specified. Actual
// GPT/FAT32/Limine deployment lands in a follow-up phase.
void cmd_installtod(const char* args) {
    if (args[0] == '\0') {
        print("usage: sudo installtod <device>   (run `lsblk` to see device names)\n");
        return;
    }
    int dev = find_ata_device_by_name(args);
    if (dev == -1) {
        print("installtod: no such device \"");
        print(args);
        print("\" (run `lsblk` to see device names)\n");
        return;
    }

    char answer[64];

    print("\n!!! WARNING (1/3) !!!\n");
    print("installtod will COMPLETELY AND PERMANENTLY ERASE the target device.\n");
    print("This cannot be undone. Make sure you know exactly what you're doing.\n");
    print("Press Enter to continue, or type anything else + Enter to abort.\n> ");
    read_line(answer);
    if (answer[0] != '\0') { print("installtod: aborted.\n"); return; }

    print("\n!!! WARNING (2/3) !!!\n");
    print("You are about to erase and install Kittix onto:\n  ");
    print_ata_device_line(dev);
    print("Double-check this is the correct device -- run `lsblk` again in another\n");
    print("terminal if you're not sure. Press Enter to continue, or type anything\n");
    print("else + Enter to abort.\n> ");
    read_line(answer);
    if (answer[0] != '\0') { print("installtod: aborted.\n"); return; }

    print("\n!!! WARNING (3/3) - LAST CHANCE !!!\n");
    print("All data on ");
    print(ata_devices[dev].name);
    print(" will be permanently destroyed.\n");
    print("3...\n"); busy_delay_tick();
    print("2...\n"); busy_delay_tick();
    print("1...\n"); busy_delay_tick();
    print("Type 'y' and press Enter to proceed, anything else to abort: ");
    read_line(answer);
    if (strcmp(answer, "y") != 0) { print("installtod: aborted.\n"); return; }

    print("\ninstalltod: confirmed target is ");
    print(ata_devices[dev].name);
    print(".\n");

    int bus = ata_devices[dev].bus;
    int drive = ata_devices[dev].drive;

    uint32_t image_bytes = (uint32_t)(_kernel_image_end - _kernel_image_start);
    uint32_t total_sectors = (image_bytes + 511) / 512;

    if (total_sectors > 65535) {
        // The boot sector's sector-count patch field is 16 bits wide.
        print("installtod: kernel image is too large for this installer ");
        print("(bootloader field is 16-bit, max ~32MB).\n");
        return;
    }

    print("Kernel image: ");
    print_uint(image_bytes);
    print(" bytes (");
    print_uint(total_sectors);
    print(" sectors).\n");

    // --- Build the boot sector: template + patched fields + a purely
    // informational classic MBR partition entry (our own bootloader never
    // reads the partition table -- it hardcodes LBA 1 -- this entry just
    // makes the disk look sane to other tools like fdisk/lsblk). ---
    uint8_t sector[512];
    for (int i = 0; i < 512; i++) sector[i] = mbr_boot_template[i];

    // the fields src/mbr_boot.asm keeps at fixed offsets 436-445
    sector[436] = (uint8_t)(total_sectors & 0xFF);
    sector[437] = (uint8_t)((total_sectors >> 8) & 0xFF);

    sector[438] = (uint8_t)(image_bytes & 0xFF);
    sector[439] = (uint8_t)((image_bytes >> 8) & 0xFF);
    sector[440] = (uint8_t)((image_bytes >> 16) & 0xFF);
    sector[441] = (uint8_t)((image_bytes >> 24) & 0xFF);

    uint32_t entry_offset = (uint32_t)(uint8_t*)_start - (uint32_t)_kernel_image_start;
    sector[442] = (uint8_t)(entry_offset & 0xFF);
    sector[443] = (uint8_t)((entry_offset >> 8) & 0xFF);
    sector[444] = (uint8_t)((entry_offset >> 16) & 0xFF);
    sector[445] = (uint8_t)((entry_offset >> 24) & 0xFF);

    int pe = 446; // first partition entry offset in a classic MBR
    sector[pe + 0] = 0x80;              // bootable
    sector[pe + 1] = 0xFE; sector[pe + 2] = 0xFF; sector[pe + 3] = 0xFF; // dummy CHS start
    sector[pe + 4] = 0x7F;              // type: reserved/experimental (not a real filesystem)
    sector[pe + 5] = 0xFE; sector[pe + 6] = 0xFF; sector[pe + 7] = 0xFF; // dummy CHS end
    sector[pe + 8] = 1; sector[pe + 9] = 0; sector[pe + 10] = 0; sector[pe + 11] = 0; // LBA start = 1
    sector[pe + 12] = (uint8_t)(total_sectors & 0xFF);
    sector[pe + 13] = (uint8_t)((total_sectors >> 8) & 0xFF);
    sector[pe + 14] = (uint8_t)((total_sectors >> 16) & 0xFF);
    sector[pe + 15] = (uint8_t)((total_sectors >> 24) & 0xFF);
    for (int i = pe + 16; i < 510; i++) sector[i] = 0; // clear remaining 3 partition entries

    print("Writing boot sector...\n");
    if (!ata_write_sector(bus, drive, 0, sector)) {
        print("installtod: FAILED writing the boot sector. Aborting before touching the kernel image.\n");
        return;
    }

    print("Writing kernel image (");
    print_uint(total_sectors);
    print(" sectors)...\n");

    for (uint32_t s = 0; s < total_sectors; s++) {
        uint8_t buf[512];
        for (int i = 0; i < 512; i++) buf[i] = 0;
        uint32_t off = s * 512;
        uint32_t remaining = image_bytes - off;
        uint32_t chunk = (remaining < 512) ? remaining : 512;
        for (uint32_t i = 0; i < chunk; i++) buf[i] = _kernel_image_start[off + i];

        if (!ata_write_sector(bus, drive, 1 + s, buf)) {
            print("installtod: FAILED writing kernel sector ");
            print_uint(s);
            print(". Disk is now in an inconsistent state -- reinstall before rebooting into it.\n");
            return;
        }
    }

    ata_flush_cache(bus, drive);

    // Sanity check: re-read the boot sector and confirm the signature landed.
    uint8_t verify[512];
    if (!ata_read_sector(bus, drive, 0, verify) || verify[510] != 0x55 || verify[511] != 0xAA) {
        print("installtod: WARNING -- could not verify the boot sector after writing. ");
        print("Do not reboot into this disk without investigating.\n");
        return;
    }

    print("\ninstalltod: done. ");
    print(ata_devices[dev].name);
    print(" now has a Kittix boot sector and kernel image installed.\n");
    print("This uses Kittix's own bootloader, not Limine -- set this disk as the boot\n");
    print("device in firmware/BIOS setup (legacy/CSM boot mode) to try it.\n");
}

// catfetch: a fastfetch-style summary -- ascii art on the left, system info
// lined up beside it row by row. Any info rows past the end of the art just
// continue in the info column alone.
void cmd_catfetch(const char* args) {
    (void)args;

    const char* art[] = {
        "      |\\      _,,,---,,_",
        "ZZZzz /,`.-'`'    -.  ;-;;,_",
        "     |,4-  ) )-,_. ,\\ (  `'-'",
        "    '---''(_/--'  `-'\\_) "
    };
    const int art_lines = 4;
    const int info_col = 32; // column where the info block starts

    char cpu_brand[49];
    cpu_get_brand(cpu_brand);

    uint32_t h, m, s;
    get_uptime_hms(&h, &m, &s);

    char user_line[64];
    strcpy(user_line, users[current_user].name);
    strcpy(user_line + strlen(user_line), "@kittix");

    char info_lines[9][64];
    strcpy(info_lines[0], user_line);
    strcpy(info_lines[1], "------------------------");
    strcpy(info_lines[2], "OS: Kittix (i686, bare metal)");
    strcpy(info_lines[3], "Kernel: kittix-kernel " KITTIX_VERSION " (custom, not Linux)");
    strcpy(info_lines[4], "Shell: kittix-sh");
    strcpy(info_lines[5], "Resolution: 80x25 (VGA text mode)");
    // The remaining lines are built with print_uint below since this
    // kernel's strcpy/strcmp-only string library has no number formatting.
    const int info_count = 9;

    int hooked = (print_hook != (void*)0); // inside a wm window: no cursor addressing
    int start_row = term_row;
    if (!hooked && term_col != 0) { print("\n"); start_row = term_row; }

    // Inside a wm window there is no room for two columns: stack art over info.
    int art_rows = art_lines;
    if (hooked) {
        for (int i = 0; i < art_lines; i++) { print(art[i]); print("\n"); }
        art_rows = 0;
    }
    int max_rows = art_rows > info_count ? art_rows : info_count;
    for (int i = 0; i < max_rows; i++) {
        if (hooked) {
            // info only; the art was printed above
        } else {
            goto_rc(start_row + i, 0);
            if (i < art_lines) print(art[i]);
            goto_rc(start_row + i, info_col);
        }
        if (i == 6) {
            print("Uptime: ");
            print_uint(h); print("h ");
            print_uint(m); print("m ");
            print_uint(s); print("s");
        } else if (i == 7) {
            print("CPU: ");
            print(cpu_brand);
        } else if (i == 8) {
            print("Memory: ");
            print_uint(heap_offset / 1024);
            print(" KB / ");
            print_uint(heap_size / 1024);
            print(" KB (heap)");
        } else if (i < info_count) {
            print(info_lines[i]);
        }
        if (hooked) print("\n");
    }

    if (hooked) { print("\n"); return; }
    goto_rc(start_row + max_rows, 0);
    print("\n");
}

void cmd_keyboard(const char* args) {                // /etc/keyboard keeps the choice for the next boot
    if (!args[0]) { print("the keyboard is: "); print(keyboard_name()); print("\nthere are: "); print(keyboard_names); print("\n"); return; }
    if (!users[current_user].is_superuser) { print("keyboard: only a superuser can change it (sudo keyboard "); print(args); print(")\n"); return; }
    if (!keyboard_set(args)) { print("keyboard: no such layout. there are: "); print(keyboard_names); print("\n"); return; }
    struct FSNode* etc = vfs_lookup("/etc");
    struct FSNode* f = vfs_lookup("/etc/keyboard");
    if (!f && etc) f = vfs_create(etc, "keyboard", 0);
    if (!f || f->is_dir || !vfs_write(f, args, strlen(args))) print("keyboard: changed, but it could not be saved\n");
}
static void print_2(int v) { if (v < 10) print("0"); print_uint((uint32_t)v); }
void cmd_date(const char* args) {
    if (args[0]) {
        if (!users[current_user].is_superuser) { print("date: only a superuser can set the clock (sudo date ...)\n"); return; }
        if (!clock_set(args)) { print("date: write it like this: sudo date 2026-12-17 14:30\n"); return; }
    }
    int h, m, d, mo, y;
    clock_read(&h, &m, &d, &mo, &y);
    print_uint((uint32_t)y); print("-"); print_2(mo); print("-"); print_2(d); print(" "); print_2(h); print(":"); print_2(m); print("\n");
}
void cmd_whoami(const char* args) {
    (void)args;
    print(users[current_user].name);
    if (users[current_user].is_superuser) print(" (superuser)");
    print("\n");
}

void cmd_users(const char* args) {
    (void)args;
    for (int i = 0; i < user_count; i++) {
        print(users[i].name);
        if (users[i].is_superuser) print(" (superuser)");
        print("\n");
    }
}

void cmd_help(const char* args) {
    if (args[0] == '\0') {
        print("Kittix - a small in-memory OS with a shell, VFS, editor,\n");
        print("password-protected multiple users, and sudo-gated admin commands.\n");
        print("Pipes:    cmd1 | cmd2   sends cmd1's output into cmd2 (e.g. ls | grep foo)\n");
        print("Redirect: cmd > file    writes cmd's output into a file instead of the screen\n");
        print("Type 'help -C' to list all commands, or 'help <command>' for details.\n");
        return;
    }
    if (strcmp(args, "-C") == 0) {
        for (int i = 0; i < COMMAND_COUNT; i++) {
            print(command_table[i].name);
            print(" - ");
            print(command_table[i].short_desc);
            print("\n");
        }
        return;
    }
    for (int i = 0; i < COMMAND_COUNT; i++) {
        if (strcmp(command_table[i].name, args) == 0) {
            print(command_table[i].long_help);
            print("\n");
            return;
        }
    }
    print("help: no such command: ");
    print(args);
    print("\n");
}

struct Command command_table[COMMAND_COUNT];
int is_command(const char* name) {                   // a built-in shell command (they come before programs)
    for (int i = 0; i < COMMAND_COUNT; i++) if (command_table[i].name && !strcmp(command_table[i].name, name)) return 1;
    return !strcmp(name, "clear") || !strcmp(name, "exit") || !strcmp(name, "sudo");
}
struct Command command_table[COMMAND_COUNT] = {
    { "help", "show system info, or list/describe commands",
        "help                 shows a short intro to the system.\n"
        "help -C              lists every command with a one-line summary.\n"
        "help <command>       shows detailed usage for a specific command.",
        0, cmd_help },
        { "mkdir", "create a directory",
            "mkdir <path> - creates a directory. mkdir -p a/b/c creates every missing folder on the way.", 0, cmd_mkdir },
            { "touch", "create an empty file",
                "touch <name> - creates a new empty file in the current directory.", 0, cmd_touch },
                { "cd", "change directory",
                    "cd <path> - moves to a directory: cd docs, cd /etc, cd ../x, cd ~.\ncd (no path) - goes to your home directory.", 0, cmd_cd },
                    { "cat", "print a file's contents",
                        "cat <name> - prints the contents of a file.\n"
                        "cat (no name, used after a pipe) - prints piped-in text, e.g. echo hi | cat",
                        0, cmd_cat },
                        { "viw", "edit a file (VI Worsened)",
                            "viw <name> - opens a tiny vi-like editor.\n"
                            "Press 'i' for insert mode, Esc for command mode, ':w' to save, ':q' or ':x' to quit.",
                            0, cmd_viw },
                            { "rm", "remove a file or directory",
                                "rm <path> - removes a file or directory (and everything in it). System directories are protected.", 0, cmd_rm },
                                { "ls", "list directory contents",
                                    "ls [path] - lists directories then files (with sizes) in a directory (default: the current one).", 0, cmd_ls },
                                    { "tree", "show a directory tree",
                                        "tree [path] - draws the folders and files below a directory (default: here).", 0, cmd_tree },
                                        { "mv", "move or rename a file or directory",
                                        "mv <from> <to> - renames, or moves into <to> if it is an existing directory.", 0, cmd_mv },
                                        { "cp", "copy a file or folder",
                                        "cp <from> <to> - copies a file, or a folder with everything in it, to a new name or into a directory.", 0, cmd_cp },
                                        { "pwd", "print working directory",
                                        "pwd - prints the path of the current directory.", 0, cmd_pwd },
                                        { "echo", "print text, or piped-in text",
                                            "echo <text> - prints the text back.\n"
                                            "echo (no text, used after a pipe) - prints piped-in text.",
                                            0, cmd_echo },
                                            { "grep", "filter piped-in text by a term",
                                                "<command> | grep <term> - prints only the lines of piped-in text containing <term>.",
                                                0, cmd_grep },
                                                { "wc", "count lines/words/chars of piped-in text",
                                                    "<command> | wc - prints the line, word, and character counts of piped-in text.",
                                                    0, cmd_wc },
                                                    { "useradd", "create a new user (sudo required)",
                                                        "sudo useradd <username> - creates a new regular user.\n"
                                                        "Must be run by a superuser using sudo. Example: sudo useradd bob",
                                                        1, cmd_useradd },
                                                        { "usermod", "grant or revoke superuser (sudo required)",
                                                            "sudo usermod -s <username> - grants superuser rights to a user.\n"
                                                            "sudo usermod -r <username> - revokes superuser rights from a user.\n"
                                                            "Must be run by a superuser using sudo. Example: sudo usermod -s bob",
                                                            1, cmd_usermod },
                                                            { "su", "switch the active user (asks for a password)",
                                                                "su <username> - switches the current shell session to another existing user.\n"
                                                                "Prompts for that user's password. The default root password is \"root\".",
                                                                0, cmd_su },
                                                                { "keyboard", "show or choose the keyboard layout",
                                                                    "keyboard             shows the layout and the ones there are.\n"
                                                                    "sudo keyboard de     changes it, also for the next boot (with kittix storage).\n"
                                                                    "Letters with marks can't be typed yet. Your password is typed with the new layout too.", 0, cmd_keyboard },
                                                                { "reboot", "restart the computer",
                                                                    "reboot - saves everything to kittix storage (if there is one) and restarts.\n"
                                                                    "reboot now - restarts even when saving fails.", 0, cmd_reboot },
                                                                { "shutdown", "turn the computer off",
                                                                    "shutdown - saves everything to kittix storage (if there is one) and turns the computer off.\n"
                                                                    "shutdown now - turns it off even when saving fails.", 0, cmd_shutdown },
                                                                { "date", "show or set the date and time",
                                                                    "date                          shows the pc's clock.\n"
                                                                    "sudo date 2026-12-17 14:30    sets it. other systems on this pc use the same clock.\n"
                                                                    "The desktop adds its time zone (control center > information) to it.", 0, cmd_date },
                                                                { "whoami", "print the current user",
                                                                    "whoami - prints the name of the current user, and whether they're a superuser.", 0, cmd_whoami },
                                                                    { "users", "list all users",
                                                                        "users - lists every user on the system and marks which ones are superusers.", 0, cmd_users },
                                                                        { "passwd", "change your own password",
                                                                            "passwd - prompts for a new password and sets it for the currently logged-in user.", 0, cmd_passwd },
                                                                            { "panic", "trigger a kernel panic (sudo required, for testing)",
                                                                                "sudo panic - halts the system with the kernel panic screen. Used to test the panic\n"
                                                                                "screen without waiting for a real unrecoverable error (like running out of memory).",
                                                                                1, cmd_panic },
                                                                                { "lsblk", "list disks and their partitions",
                                                                                    "lsblk - lists ide and nvme disks with their partitions, sizes and types, and\n"
                                                                                    "marks the one holding kittix storage. Use a disk name (e.g. ata0-master) for\n"
                                                                                    "installtod, and a partition name (e.g. nvme0p4) for mkkfs.",
                                                                                    0, cmd_lsblk },
                                                                                { "mkkfs", "make a partition kittix storage, so files survive reboots (sudo, ERASES it)",
                                                                                    "sudo mkkfs <partition or blank disk> - erases it and keeps your files, folders and\n"
                                                                                    "users there from then on: saved after every command and every few seconds in the\n"
                                                                                    "desktop, loaded at boot. Refuses anything that looks formatted or belongs to the\n"
                                                                                    "firmware or windows. On a laptop: shrink a windows volume in Disk Management, create\n"
                                                                                    "a new partition in the free space WITHOUT formatting it, then mkkfs it.",
                                                                                    1, cmd_mkkfs },
                                                                                { "remote", "control the desktop from a phone's web browser",
                                                                                    "remote [off] - starts a small web server: open the address it prints on a phone on\n"
                                                                                    "the same network and enter the pin. the page shows the desktop live; tap to click,\n"
                                                                                    "drag to drag, and type in its text box. works while the desktop (wm) runs.",
                                                                                    0, cmd_remote },
                                                                                { "ping", "send icmp echo requests to an ip address or host name",
                                                                                    "ping <ip or name> [count] - e.g. ping 1.1.1.1 or ping google.com. sends <count>\n"
                                                                                    "pings (default 4), one a second. the first network command brings the card up\n"
                                                                                    "and gets an address (and dns server) by dhcp. needs a wired intel e1000-family\n"
                                                                                    "or realtek rtl8125 card; wi-fi is not supported.",
                                                                                    0, cmd_ping },
                                                                                { "pkg", "install, remove and check software packages (.kpkg)",
                                                                                    "pkg install <file.kpkg> - checks and installs a package (sudo). pkg remove [-f] <name>\n"
                                                                                    "removes one, refusing if another package needs it (-f: anyway). pkg list, pkg info\n"
                                                                                    "<name or file>, pkg verify [name] checks installed files against their checksums.\n"
                                                                                    "pkg make <name> <version> <program> [description] packages a program you built.",
                                                                                    0, cmd_pkg },
                                                                                { "update", "update kittix and its packages from the internet",
                                                                                    "update - gets the newest package list, upgrades installed packages, and installs\n"
                                                                                    "a newer kittix if there is one (signed and checked; it starts on the next restart).\n"
                                                                                    "needs sudo. pkg update only says what is new.",
                                                                                    0, cmd_update },
                                                                                { "sync", "save files to kittix storage now",
                                                                                    "sync - saves every file, folder and user to kittix storage right away and says how\n"
                                                                                    "much was written. Saving also happens automatically; see mkkfs.",
                                                                                    0, cmd_sync },
                                                                                    { "installtod", "install Kittix to a disk (sudo required, DESTRUCTIVE)",
                                                                                        "sudo installtod <device> - erases <device> and installs Kittix onto it.\n"
                                                                                        "Run `lsblk` first to find the device name. This is destructive: it walks you\n"
                                                                                        "through three warnings (showing the exact device before the point of no\n"
                                                                                        "return) and a final timed confirmation before touching anything.\n"
                                                                                        "Uses Kittix's own custom boot sector (not Limine) plus a raw copy of the\n"
                                                                                        "currently running kernel image -- no filesystem is involved.",
                                                                                        1, cmd_installtod },
                                                                                        { "catfetch", "show a fastfetch-style system summary",
                                                                                            "catfetch - prints Kittix's ascii art alongside uptime, CPU, memory,\n"
                                                                                            "and kernel info. Uptime comes from a real PIT-driven timer.",
                                                                                            0, cmd_catfetch },
                                                                                            { "wm", "start the desktop, or another window manager",
                                                                                                "wm [WIDTHxHEIGHT] - starts the desktop (the package desktop), e.g. wm 1920x1080.\n"
                                                                                                "the default is the last size used. inside it, F11 opens the applications menu.\n"
                                                                                                "wm <program> - starts another window manager, e.g. wm tile. F10 always leaves.\n"
                                                                                                "the kernel has no desktop itself: sudo pkg install desktop (or tile).\n"
                                                                                                "needs a bochs-vbe display (qemu -vga std) or a pc with a linear framebuffer.",
                                                                                                0, cmd_wm },
};

// --- Command line parsing & execution (handles `sudo`, `|` pipes, `>` redirect) ---

char* trim(char* s) {
    while (*s == ' ') s++;
    int len = (int)strlen(s);
    while (len > 0 && s[len - 1] == ' ') { s[len - 1] = '\0'; len--; }
    return s;
}

// Splits `line` into `cmd_out` (first whitespace-delimited token, bounded to 63 chars)
// and `args_out` (the rest, trimmed of leading spaces).
void split_cmd_args(const char* line, char* cmd_out, char* args_out) {
    int i = 0;
    while (line[i] != '\0' && line[i] != ' ' && i < 63) { cmd_out[i] = line[i]; i++; }
    cmd_out[i] = '\0';
    while (line[i] == ' ') i++;
    strcpy(args_out, line + i);
}

void run_command(const char* cmd, const char* args, int used_sudo) {
    for (int i = 0; i < COMMAND_COUNT; i++) {
        if (strcmp(command_table[i].name, cmd) == 0) {
            if (command_table[i].requires_sudo && !(used_sudo && users[current_user].is_superuser)) {
                print(cmd);
                print(": permission denied - must be run by a superuser with sudo\n");
                return;
            }
            command_table[i].handler(args);
            return;
        }
    }
    struct FSNode* prog = prog_find(cmd);             // a program file: /bin/<cmd>, or a path
    if (prog) { prog_run_here(prog, cmd, args); return; }
    print("Unknown statement.\n");
}

#define MAX_PIPE_STAGES 8

void execute_line(char* line) {
    // Split off a trailing `> file` (or `>> file`, append) redirect target, if present.
    char* redirect_target = (void*)0;
    int append = 0;
    char* gt = line;
    while (*gt != '\0' && *gt != '>') gt++;
    if (*gt == '>') {
        *gt = '\0';
        if (gt[1] == '>') { append = 1; gt++; }
        redirect_target = trim(gt + 1);
    }

    // Split the remaining line into pipeline stages on `|`.
    char* stages[MAX_PIPE_STAGES];
    int stage_count = 0;
    char* s = line;
    stages[stage_count++] = s;
    while (*s != '\0' && stage_count < MAX_PIPE_STAGES) {
        if (*s == '|') {
            *s = '\0';
            stages[stage_count++] = s + 1;
        }
        s++;
    }

    g_stdin_data = (void*)0;

    for (int i = 0; i < stage_count; i++) {
        char* stage = trim(stages[i]);
        if (stage[0] == '\0') continue;

        int used_sudo = 0;
        if (strncmp(stage, "sudo ", 5) == 0) {
            used_sudo = 1;
            stage += 5;
            while (*stage == ' ') stage++;
        } else if (strcmp(stage, "sudo") == 0) {
            print("usage: sudo <command>\n");
            continue;
        }

        char cmd_tok[64];
        char args_buf[256];
        split_cmd_args(stage, cmd_tok, args_buf);

        int is_last = (i == stage_count - 1);
        int should_capture = !is_last || (redirect_target != (void*)0);

        if (should_capture) redir_start();
        run_command(cmd_tok, args_buf, used_sudo);

        if (should_capture) {
            redir_stop();
            if (is_last && redirect_target != (void*)0) {
                struct FSNode* target = find_node(redirect_target);
                if (target == (void*)0) {
                    vfs_touch(redirect_target);
                    target = find_node(redirect_target);
                }
                if (target != (void*)0 && !target->is_dir && vfs_can_write(target)) {
                    uint32_t old = append && target->data ? (target->size ? target->size : (uint32_t)strlen(target->data)) : 0;
                    char* b = old ? (char*)kmalloc(old + (uint32_t)redir_pos + 1) : redir_buffer;
                    if (b && old) { memcpy(b, target->data, old); memcpy(b + old, redir_buffer, (uint32_t)redir_pos); }
                    if (!b || !vfs_write(target, b, old + (uint32_t)redir_pos)) print("could not write to file: out of memory\n");
                    if (b && old) kfree(b);
                    target->size = 0;
                } else {
                    print("could not write to file: ");
                    print(redirect_target);
                    print("\n");
                }
            } else {
                int n = redir_pos;
                if (n > REDIR_BUF_SIZE - 1) n = REDIR_BUF_SIZE - 1;
                for (int k = 0; k < n; k++) stdin_holding[k] = redir_buffer[k];
                stdin_holding[n] = '\0';
                g_stdin_data = stdin_holding;
            }
        } else {
            g_stdin_data = (void*)0;
        }
    }
}

// --- Login ---
// Asks for a username then a password, looping until valid credentials are
// given, then sets current_user. Shown at every boot.
void login_prompt() {
    while (1) {
        print("Kittix login: ");
        char uname[32];
        read_line(uname);

        int idx = user_find(uname);
        if (idx == -1) {
            print("Login incorrect\n\n");
            continue;
        }

        print("Password: ");
        char pass[32];
        read_password(pass); // echoes '\n' itself

        if (!pw_check(idx, pass)) {
            print("Login incorrect\n\n");
            continue;
        }

        current_user = idx;
        return;
    }
}

// --- Main Kernel Execution ---
// the biggest stretch of free ram (below 4 gb, past the kernel) from the bootloader's memory map.
// big, short-lived buffers (web pages) live there instead of in the kernel image.
uint32_t ram_free_base = 0, ram_free_size = 0, rm_mem = 0;
static uint32_t boot_mod, boot_mod_len;               // a file the bootloader loaded next to us: the desktop's package
extern char _kernel_bss_end[];
static void ram_init(uint32_t magic, uint32_t info) {
    uint32_t lo = ((uint32_t)_kernel_bss_end + 0xFFFFF) & ~0xFFFFFu;   // first whole megabyte after us
    volatile uint32_t* mbi = (volatile uint32_t*)info;
    if (magic == 0x2BADB002u && (mbi[0] & (1u << 3)) && mbi[5]) {   // modules: the first one
        volatile uint32_t* mod = (volatile uint32_t*)mbi[6];
        boot_mod = mod[0]; boot_mod_len = mod[1] - mod[0];
    }
    if (magic == 0x2BADB002u && (*(volatile uint32_t*)info & (1u << 6))) {   // multiboot flags: memory map present
        uint32_t len = *(volatile uint32_t*)(info + 44), at = *(volatile uint32_t*)(info + 48), end = at + len;
        while (at < end) {
            volatile uint32_t* e = (volatile uint32_t*)at;      // size, base (64), length (64), type
            uint32_t b = e[1], bhi = e[2], l = e[3], lhi = e[4], type = e[5];
            at += e[0] + 4;
            if ((type == 3 || type == 4) && !bhi && !lhi) power_zone(b, l);   // acpi tables
            if (type != 1 || bhi) continue;                     // not plain ram, or above 4 gb
            unsigned long long top = (unsigned long long)b + ((unsigned long long)lhi << 32 | l);
            if (top > 0xFFFFF000u) top = 0xFFFFF000u;
            if (b < lo) b = lo;
            if (top > b && top - b > ram_free_size) { ram_free_base = b; ram_free_size = (uint32_t)(top - b); }
        }
    }
    // shortcut: the mbr loader (installtod) passes no memory map; assume 128 mb above the kernel, like any pc since ~2005
    if (!ram_free_size) { ram_free_base = lo; ram_free_size = 128u << 20; }
    // 64-80 mb is where programs see their own memory (src/prog.c maps each one there while it runs), so
    // kernel data must not live at those addresses: start the free block after it
    uint32_t prog_end = 80u << 20;
    if (ram_free_base < prog_end) {
        uint32_t cut = prog_end - ram_free_base;
        ram_free_size = ram_free_size > cut ? ram_free_size - cut : 0;
        ram_free_base = prog_end;
    }
    if (boot_mod_len) {                               // out of the way of everything that follows
        uint32_t keep = (boot_mod_len + 0xFFFFFu) & ~0xFFFFFu;
        if (ram_free_size >= keep + (64u << 20)) { memmove((void*)ram_free_base, (void*)boot_mod, boot_mod_len); boot_mod = ram_free_base; ram_free_base += keep; ram_free_size -= keep; }
        else boot_mod_len = 0;
    }
    if (ram_free_size >= (64u << 20) + RM_BYTES) { rm_mem = ram_free_base; ram_free_base += RM_BYTES; ram_free_size -= RM_BYTES; }
    // files: a quarter of what is left (at least 16 mb, at most 1 gb); programs and the desktop share the rest
    uint32_t hs = (ram_free_size / 4) & ~0xFFFFFu;
    if (hs > (1u << 30)) hs = 1u << 30;
    if (hs < (16u << 20) && ram_free_size >= (64u << 20)) hs = 16u << 20;
    if (hs >= (16u << 20)) { heap_init((uint8_t*)ram_free_base, hs); ram_free_base += hs; ram_free_size -= hs; }
    else heap_init(heap_boot, sizeof heap_boot);      // a tiny pc: 4 mb in the kernel image
    heap_selftest();
}

void kernel_main(uint32_t mb_magic, uint32_t mb_info) {
    fb_console = gfx_use_boot_fb(mb_magic, mb_info);   // first these two, before anything can overwrite the bootloader's info
    ram_init(mb_magic, mb_info);
    if (fb_console) vga_buffer = con_cells;
    clear_screen();                 // wipe whatever the bios / bootloader left on screen
    vfs_init();
    users_init();
    ata_scan();
    gdt_init();                     // our own segments (user mode needs them) before the idt uses them
    timer_init();
    prog_init();                    // system calls for programs, and cpu fault handlers
    usb_init();
    disk_scan();
    fs_populate(!kfs_mount());
    install_programs();

    print("Kittix booting...\n\n");
    if (boot_mod_len) pkg_boot((const char*)boot_mod, boot_mod_len);
    struct FSNode* kb = vfs_lookup("/etc/keyboard");
    if (kb && !kb->is_dir) keyboard_set(kb->data);
    if (!wm_boot()) {                    // the desktop, if one is installed: it has its own login screen
        login_prompt();
        current_dir = user_home(current_user);
    }
    {
        struct FSNode* motd = vfs_lookup("/etc/motd");
        if (motd && !motd->is_dir && motd->data[0]) { print("\n"); print(motd->data); }
    }
    print("\nWelcome to Kittix. Type 'help' to get started.\n");
    if (!prog_find("desktop")) print("No desktop is installed: sudo pkg refresh, sudo pkg install desktop, wm\n");
    print("\n");
    char buffer[256];

    while (1) {
        if (!kfs_save(0)) print("storage: saving FAILED (run `sync` for details)\n");
        print("[kittix@");
        print(users[current_user].name);
        print(" ");
        print(vfs_prompt_name());
        print("]$ ");

        read_line(buffer);

        if (buffer[0] != '\0') {
            execute_line(buffer);
        }
    }
}
