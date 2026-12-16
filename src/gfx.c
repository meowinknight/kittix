// gfx.c - framebuffer driver and 2d drawing.
//
// how we get pixels: qemu's default "std" vga card (and bochs, and virtualbox's
// vboxvga) has the "bochs vbe" extension. it is a handful of 16-bit registers on
// ports 0x1ce/0x1cf: write the resolution + depth, flip the enable bit, and the
// card shows a linear framebuffer. the framebuffer's address is the first pci
// bar of the card, so we find the card by scanning pci bus 0.
//
// going back: the text screen's font lives in vga memory that the framebuffer
// overwrites, so we save the font before switching and put it back afterwards.
#include "gfx.h"

extern const unsigned char font8x16[95][16];

// ---------------------------------------------------------------- bochs vbe
enum {
    bga_port_index = 0x1CE, bga_port_data = 0x1CF,
    bga_idx_id = 0, bga_idx_xres = 1, bga_idx_yres = 2, bga_idx_bpp = 3,
    bga_idx_enable = 4, bga_idx_virt_w = 6, bga_idx_vram64k = 0x0A,
    bga_enabled = 0x01, bga_lfb = 0x40
};

static void bga_write(uint16_t idx, uint16_t v) { outw(bga_port_index, idx); outw(bga_port_data, v); }
static uint16_t bga_read(uint16_t idx) { outw(bga_port_index, idx); return inw(bga_port_data); }

// returns the framebuffer address of a bochs-vbe compatible card, or 0
static uint32_t find_lfb(void) {
    for (int dev = 0; dev < 32; dev++) {
        uint32_t id = pci_r32(0, dev, 0, 0);
        // 1234:1111 = qemu std vga / bochs, 80ee:beef = virtualbox vboxvga
        if (id != 0x11111234u && id != 0xBEEF80EEu) continue;
        uint32_t cmd = pci_r32(0, dev, 0, 4);
        if (!(cmd & 2)) pci_w32(0, dev, 0, 4, cmd | 2);       // turn on memory space
        return pci_r32(0, dev, 0, 0x10) & ~0xFu;               // bar0
    }
    return 0;
}

// ---------------------------------------------------------------- text-mode font save / restore
static uint8_t saved_font[8192];       // 256 glyphs x 32 bytes, vga plane 2
static int font_saved = 0;

static uint8_t vrd(uint16_t ip, uint8_t idx) { outb(ip, idx); return inb((uint16_t)(ip + 1)); }
static void vwr(uint16_t ip, uint8_t idx, uint8_t v) { outb(ip, idx); outb((uint16_t)(ip + 1), v); }

// save=1 copies the font out of vga plane 2, save=0 writes it back
static void vga_font_io(int save) {
    uint8_t s2 = vrd(0x3C4, 2), s4 = vrd(0x3C4, 4);
    uint8_t g1 = vrd(0x3CE, 1), g3 = vrd(0x3CE, 3), g4 = vrd(0x3CE, 4);
    uint8_t g5 = vrd(0x3CE, 5), g6 = vrd(0x3CE, 6), g8 = vrd(0x3CE, 8);

    vwr(0x3C4, 2, 0x04);      // write only plane 2
    vwr(0x3C4, 4, 0x07);      // sequential memory, no odd/even
    vwr(0x3CE, 4, 0x02);      // read plane 2
    vwr(0x3CE, 5, 0x00);      // write mode 0, read mode 0
    vwr(0x3CE, 6, 0x04);      // map vga memory at 0xa0000
    vwr(0x3CE, 1, 0x00);
    vwr(0x3CE, 3, 0x00);
    vwr(0x3CE, 8, 0xFF);

    volatile uint8_t* p = (volatile uint8_t*)0xA0000;
    if (save) { for (int i = 0; i < 8192; i++) saved_font[i] = p[i]; font_saved = 1; }
    else if (font_saved) { for (int i = 0; i < 8192; i++) p[i] = saved_font[i]; }

    vwr(0x3C4, 2, s2); vwr(0x3C4, 4, s4);
    vwr(0x3CE, 1, g1); vwr(0x3CE, 3, g3); vwr(0x3CE, 4, g4);
    vwr(0x3CE, 5, g5); vwr(0x3CE, 6, g6); vwr(0x3CE, 8, g8);
}

// ---------------------------------------------------------------- text-mode register save / restore
// turning bochs vbe on also rewrites the standard vga registers into a graphics-mode setup, and
// turning it off does not undo that. so we snapshot every standard register before the switch
// and write the snapshot back afterwards, which puts the card back into 80x25 text mode.
static uint8_t r_misc, r_seq[5], r_crtc[25], r_gc[9], r_ac[21];
static int regs_saved = 0;

static void vga_regs_save(void) {
    r_misc = inb(0x3CC);
    for (int i = 0; i < 5; i++) r_seq[i] = vrd(0x3C4, (uint8_t)i);
    for (int i = 0; i < 25; i++) r_crtc[i] = vrd(0x3D4, (uint8_t)i);
    for (int i = 0; i < 9; i++) r_gc[i] = vrd(0x3CE, (uint8_t)i);
    for (int i = 0; i < 21; i++) {
        inb(0x3DA);                              // reset the attribute flip-flop
        outb(0x3C0, (uint8_t)(i | 0x20));
        r_ac[i] = inb(0x3C1);
    }
    regs_saved = 1;
}

static void vga_regs_restore(void) {
    if (!regs_saved) return;
    outb(0x3C2, r_misc);
    vwr(0x3C4, 0, 0x01);                         // synchronous reset while we reprogram
    for (int i = 1; i < 5; i++) vwr(0x3C4, (uint8_t)i, r_seq[i]);
    vwr(0x3C4, 0, 0x03);
    vwr(0x3D4, 0x11, (uint8_t)(r_crtc[0x11] & 0x7F));   // unlock crtc regs 0-7
    for (int i = 0; i < 25; i++) vwr(0x3D4, (uint8_t)i, r_crtc[i]);
    for (int i = 0; i < 9; i++) vwr(0x3CE, (uint8_t)i, r_gc[i]);
    for (int i = 0; i < 21; i++) {
        inb(0x3DA);
        outb(0x3C0, (uint8_t)i);
        outb(0x3C0, r_ac[i]);
    }
    inb(0x3DA);
    outb(0x3C0, 0x20);                           // screen back on
}

// ---------------------------------------------------------------- vesa vbe through the bios (real hardware)
// no bochs vbe? then ask the video bios with int 10h, through the real-mode
// trampoline in rm_int10.asm. only works when booted in bios/csm mode.
#include "rm_int10_blob.h"

void* memcpy(void* dst, const void* src, size_t n);
static uint32_t vram_bytes = 16u * 1024 * 1024;

struct rm_regs { uint32_t eax, ebx, ecx, edx, esi, edi; uint16_t es; };
#define RM ((volatile struct rm_regs*)0x6F00)        // must match RM_REGS in rm_int10.asm
#define VBE_INFO ((volatile uint8_t*)0x6000)         // 512-byte controller info buffer
#define VBE_MODE ((volatile uint8_t*)0x6200)         // 256-byte mode info buffer

static uint16_t rd16(volatile uint8_t* p, int o) { return (uint16_t)(p[o] | (p[o + 1] << 8)); }
static uint32_t rd32(volatile uint8_t* p, int o) { return rd16(p, o) | ((uint32_t)rd16(p, o + 2) << 16); }

static uint16_t int10(uint32_t ax, uint32_t bx, uint32_t cx, uint16_t es, uint32_t di) {
    RM->eax = ax; RM->ebx = bx; RM->ecx = cx; RM->edx = 0; RM->esi = 0; RM->edi = di; RM->es = es;
    ((void (*)(void))0x7000)();
    return (uint16_t)RM->eax;
}

struct vmode { uint16_t w, h, num, pitch; uint32_t phys; };
static struct vmode vmodes[64];
static int vmode_n = -1;                              // -1 = not probed yet
static int use_vbe = 0;

// fills vmodes[] with every 32-bit linear-framebuffer mode the bios offers. 1 = vbe present
static int vbe_probe(void) {
    if (vmode_n >= 0) return vmode_n > 0;
    vmode_n = 0;
    uint16_t seg = *(volatile uint16_t*)0x42;         // int 10h vector must point into bios rom
    if (seg < 0x8000 || seg == 0xFFFF) return 0;
    memcpy((void*)0x7000, rm_int10_blob, sizeof rm_int10_blob);

    VBE_INFO[0] = 'V'; VBE_INFO[1] = 'B'; VBE_INFO[2] = 'E'; VBE_INFO[3] = '2';
    if (int10(0x4F00, 0, 0, 0, 0x6000) != 0x004F) return 0;
    if (VBE_INFO[0] != 'V' || VBE_INFO[1] != 'E' || VBE_INFO[2] != 'S' || VBE_INFO[3] != 'A') return 0;
    uint16_t ver = rd16(VBE_INFO, 4);
    vram_bytes = (uint32_t)rd16(VBE_INFO, 18) * 65536u;
    volatile uint16_t* list = (volatile uint16_t*)(((uint32_t)rd16(VBE_INFO, 16) << 4) + rd16(VBE_INFO, 14));
    uint16_t nums[128];
    int n = 0;
    while (n < 128 && list[n] != 0xFFFF) { nums[n] = list[n]; n++; }   // copy first: 4f01 may reuse the buffer

    for (int i = 0; i < n && vmode_n < 64; i++) {
        if (int10(0x4F01, 0, nums[i], 0, 0x6200) != 0x004F) continue;
        uint16_t attr = rd16(VBE_MODE, 0);
        if ((attr & 0x81) != 0x81) continue;          // supported + linear framebuffer
        if (VBE_MODE[25] != 32 || VBE_MODE[27] != 6) continue;   // 32 bpp, direct colour
        uint16_t bpl = rd16(VBE_MODE, ver >= 0x300 ? 50 : 16);
        struct vmode* m = &vmodes[vmode_n++];
        m->w = rd16(VBE_MODE, 18); m->h = rd16(VBE_MODE, 20);
        m->num = nums[i]; m->pitch = (uint16_t)(bpl / 4); m->phys = rd32(VBE_MODE, 40);
    }
    return vmode_n > 0;
}

static struct vmode* vbe_find(int w, int h) {
    for (int i = 0; i < vmode_n; i++) if (vmodes[i].w == w && vmodes[i].h == h) return &vmodes[i];
    return (struct vmode*)0;
}

// ---------------------------------------------------------------- state
int gfx_w = 1024, gfx_h = 768;
static uint32_t bb[gfx_max_w * gfx_max_h] __attribute__((aligned(16)));   // back buffer (8 mb)
static volatile uint32_t* lfb = (volatile uint32_t*)0;
static int lfb_pitch = 1024;                          // framebuffer row length in pixels (vbe may pad rows)

// framebuffer the bootloader set up (uefi boots). when there is one, it is the only
// screen: the text console is drawn into it and wm uses it at its fixed size.
static volatile uint32_t* bfb = (volatile uint32_t*)0;
static int bfb_pitch, bfb_w, bfb_h;
static int con_valid = 0;                             // 0 = console must be fully redrawn
static int is_open = 0;

// clip rectangle, as x0,y0 inclusive .. x1,y1 exclusive
static int cx0 = 0, cy0 = 0, cx1 = gfx_max_w, cy1 = gfx_max_h;
static int clip_stack[8][4];
static int clip_depth = 0;

int gfx_is_open(void) { return is_open; }

void gfx_clip_reset(void) { cx0 = 0; cy0 = 0; cx1 = gfx_w; cy1 = gfx_h; clip_depth = 0; }

void gfx_clip_push(int x, int y, int w, int h) {
    if (clip_depth < 8) {
        clip_stack[clip_depth][0] = cx0; clip_stack[clip_depth][1] = cy0;
        clip_stack[clip_depth][2] = cx1; clip_stack[clip_depth][3] = cy1;
        clip_depth++;
    }
    if (x > cx0) cx0 = x;
    if (y > cy0) cy0 = y;
    if (x + w < cx1) cx1 = x + w;
    if (y + h < cy1) cy1 = y + h;
    if (cx1 < cx0) cx1 = cx0;
    if (cy1 < cy0) cy1 = cy0;
}

void gfx_clip_pop(void) {
    if (clip_depth == 0) return;
    clip_depth--;
    cx0 = clip_stack[clip_depth][0]; cy0 = clip_stack[clip_depth][1];
    cx1 = clip_stack[clip_depth][2]; cy1 = clip_stack[clip_depth][3];
}

// ---------------------------------------------------------------- mouse cursor sprites
// 0 = transparent, 1 = white, 2 = black. 16 wide, 20 tall.
#define spr_w 16
#define spr_h 20
static uint8_t spr[cur_shapes][spr_h][spr_w];
static int spr_hx[cur_shapes], spr_hy[cur_shapes];

static const char* const arrow_art[] = {
    "X               ", "XX              ", "X.X             ", "X..X            ",
    "X...X           ", "X....X          ", "X.....X         ", "X......X        ",
    "X.......X       ", "X........X      ", "X.....XXXXX     ", "X..X..X         ",
    "X.X X..X        ", "XX  X..X        ", "X    X..X       ", "     X..X       ",
    "      XX        ",
};

static const char* const hand_art[] = {
    "     XX         ", "    X..X        ", "    X..X        ", "    X..X        ", "    X..XXX      ",
    "    X..X..XXX   ", "    X..X..X..XX ", " XX X..X..X..X.X", "X..XX..........X", "X...X..........X",
    " X.............X", "  X............X", "  X...........X ", "   X..........X ", "    X........X  ",
    "    X........X  ", "    XXXXXXXXXX  ",
};

// draws a 1px white shape into spr[s], then wraps it in a black outline
static void sprite_outline(int s) {
    static uint8_t tmp[spr_h][spr_w];
    for (int y = 0; y < spr_h; y++) for (int x = 0; x < spr_w; x++) tmp[y][x] = spr[s][y][x];
    for (int y = 0; y < spr_h; y++) {
        for (int x = 0; x < spr_w; x++) {
            if (tmp[y][x]) continue;
            for (int dy = -1; dy <= 1; dy++) for (int dx = -1; dx <= 1; dx++) {
                int nx = x + dx, ny = y + dy;
                if (nx >= 0 && ny >= 0 && nx < spr_w && ny < spr_h && tmp[ny][nx]) spr[s][y][x] = 2;
            }
        }
    }
}

static void sprites_build(void) {
    for (int s = 0; s < cur_shapes; s++)
        for (int y = 0; y < spr_h; y++) for (int x = 0; x < spr_w; x++) spr[s][y][x] = 0;

    // arrow: hand-drawn ascii art ('X' = black, '.' = white)
    for (int y = 0; y < 17; y++) for (int x = 0; x < spr_w; x++) {
        char c = arrow_art[y][x];
        spr[cur_arrow][y][x] = (c == 'X') ? 2 : (c == '.') ? 1 : 0;
    }
    spr_hx[cur_arrow] = 0; spr_hy[cur_arrow] = 0;

    // resize cursors: a line with an arrow head on each end, then outlined
    for (int i = 1; i <= 14; i++) { spr[cur_ew][8][i] = 1; spr[cur_ns][i][8] = 1; }
    for (int i = 1; i <= 4; i++) {
        spr[cur_ew][8 - i][1 + i] = 1; spr[cur_ew][8 + i][1 + i] = 1;
        spr[cur_ew][8 - i][14 - i] = 1; spr[cur_ew][8 + i][14 - i] = 1;
        spr[cur_ns][1 + i][8 - i] = 1; spr[cur_ns][1 + i][8 + i] = 1;
        spr[cur_ns][14 - i][8 - i] = 1; spr[cur_ns][14 - i][8 + i] = 1;
    }
    for (int i = 2; i <= 13; i++) { spr[cur_nwse][i][i] = 1; spr[cur_nesw][i][15 - i] = 1; }
    for (int i = 0; i <= 4; i++) {
        spr[cur_nwse][2][2 + i] = 1; spr[cur_nwse][2 + i][2] = 1;
        spr[cur_nwse][13][13 - i] = 1; spr[cur_nwse][13 - i][13] = 1;
        spr[cur_nesw][2][13 - i] = 1; spr[cur_nesw][2 + i][13] = 1;
        spr[cur_nesw][13][2 + i] = 1; spr[cur_nesw][13 - i][2] = 1;
    }
    for (int y = 0; y < 17; y++) for (int x = 0; x < spr_w; x++) spr[cur_hand][y][x] = hand_art[y][x] == 'X' ? 2 : hand_art[y][x] == '.';
    spr_hx[cur_hand] = 5; spr_hy[cur_hand] = 0;
    for (int s = cur_ew; s < cur_hand; s++) { sprite_outline(s); spr_hx[s] = 8; spr_hy[s] = 8; }
}

static int cur_x = 0, cur_y = 0, cur_shape = 0, cur_visible = 0;

// copy a back-buffer rectangle to the screen (clamped, no cursor)
static void blit(int x, int y, int w, int h) {
    if (x < 0) { w += x; x = 0; }
    if (y < 0) { h += y; y = 0; }
    if (x + w > gfx_w) w = gfx_w - x;
    if (y + h > gfx_h) h = gfx_h - y;
    if (w <= 0 || h <= 0) return;
    for (int r = 0; r < h; r++) {
        const uint32_t* src = bb + (y + r) * gfx_w + x;
        volatile uint32_t* dst = lfb + (y + r) * lfb_pitch + x;
        int n = w;
        __asm__ volatile("rep movsl" : "+D"(dst), "+S"(src), "+c"(n) : : "memory");
    }
}

static void cursor_draw(void) {
    int ox = cur_x - spr_hx[cur_shape], oy = cur_y - spr_hy[cur_shape];
    for (int y = 0; y < spr_h; y++) {
        int py = oy + y;
        if (py < 0 || py >= gfx_h) continue;
        for (int x = 0; x < spr_w; x++) {
            int px = ox + x;
            uint8_t v = spr[cur_shape][y][x];
            if (!v || px < 0 || px >= gfx_w) continue;
            lfb[py * lfb_pitch + px] = (v == 1) ? 0xFFFFFF : 0x000000;
        }
    }
    cur_visible = 1;
}

void gfx_cursor(int x, int y, int shape) {
    if (!is_open) return;
    if (cur_visible) blit(cur_x - spr_hx[cur_shape], cur_y - spr_hy[cur_shape], spr_w, spr_h);
    cur_x = x; cur_y = y; cur_shape = shape;
    cursor_draw();
}

uint32_t* gfx_back(void) { return bb; }

void gfx_present(int x, int y, int w, int h) {
    if (!is_open) return;
    blit(x, y, w, h);
    if (cur_visible) cursor_draw();
}

// ---------------------------------------------------------------- open / close
// programs the card for w x h x 32 and checks that it took. does not touch our state.
static int bga_set(int w, int h) {
    bga_write(bga_idx_enable, 0);
    bga_write(bga_idx_xres, (uint16_t)w);
    bga_write(bga_idx_yres, (uint16_t)h);
    bga_write(bga_idx_bpp, 32);
    bga_write(bga_idx_enable, bga_enabled | bga_lfb);
    // the framebuffer rows must be exactly w pixels apart: blit() relies on it
    return bga_read(bga_idx_xres) == w && bga_read(bga_idx_yres) == h && bga_read(bga_idx_virt_w) == w;
}

// vbe path: switch to the bios mode for w x h and point lfb at it
static int vbe_set(int w, int h) {
    struct vmode* m = vbe_find(w, h);
    if (!m || int10(0x4F02, m->num | 0x4000u, 0, 0, 0) != 0x004F) return 0;   // 0x4000 = linear framebuffer
    lfb = (volatile uint32_t*)m->phys;
    lfb_pitch = m->pitch;
    return 1;
}

static int card_set(int w, int h) {
    if (bfb) return 0;
    if (use_vbe) return vbe_set(w, h);
    if (!bga_set(w, h)) return 0;
    lfb_pitch = w;
    return 1;
}

static void vram_probe(void) {
    uint16_t v = bga_read(bga_idx_vram64k);           // video memory in 64 kb units (newer cards)
    vram_bytes = (v >= 0x40 && v != 0xFFFF) ? (uint32_t)v * 65536u : 16u * 1024 * 1024;
}

int gfx_mode_ok(int w, int h) {
    if (bfb) return is_open && w == gfx_w && h == gfx_h;   // fixed size: no mode switching without a bios
    if (w < 640 || h < 480 || w > gfx_max_w || h > gfx_max_h) return 0;
    if (use_vbe && !vbe_find(w, h)) return 0;
    return (uint32_t)w * (uint32_t)h * 4u <= vram_bytes;
}

// ---------------------------------------------------------------- write-combining
// firmware usually leaves the framebuffer uncached: every pixel write then waits for the bus, and
// a full-window blit takes tens of milliseconds (the pointer visibly stalls). a variable mtrr of type
// write-combining batches those writes. paging is off, so mtrrs alone decide the memory type.
static void cpuid(uint32_t leaf, uint32_t* a, uint32_t* d) { uint32_t b, c; __asm__ volatile("cpuid" : "=a"(*a), "=b"(b), "=c"(c), "=d"(*d) : "a"(leaf), "c"(0)); }
static void rdmsr(uint32_t m, uint32_t* lo, uint32_t* hi) { __asm__ volatile("rdmsr" : "=a"(*lo), "=d"(*hi) : "c"(m)); }
static void wrmsr(uint32_t m, uint32_t lo, uint32_t hi) { __asm__ volatile("wrmsr" : : "a"(lo), "d"(hi), "c"(m)); }

static void lfb_write_combine(uint32_t base, uint32_t bytes) {
    static uint32_t done = 0;
    uint32_t a, d, lo, hi;
    if (base == done) return;
    cpuid(1, &a, &d);
    if (!(d & (1u << 12))) return;                    // no mtrrs
    rdmsr(0xFE, &lo, &hi);                            // mtrrcap
    if (!(lo & (1u << 10))) return;                   // no write-combining type
    int n = (int)(lo & 0xFF);
    uint32_t size = 4096;
    while (size < bytes && size < 0x80000000u) size <<= 1;
    if (base & (size - 1)) return;                    // an mtrr covers an aligned power of two; don't spill onto other devices
    cpuid(0x80000000u, &a, &d);
    uint32_t bits = 36;
    if (a >= 0x80000008u) { cpuid(0x80000008u, &a, &d); bits = a & 0xFF; }
    int slot = -1;
    for (int i = 0; i < n; i++) {
        uint32_t blo, bhi;
        rdmsr(0x201 + 2 * (uint32_t)i, &lo, &hi);
        rdmsr(0x200 + 2 * (uint32_t)i, &blo, &bhi);
        if (!(lo & 0x800)) { if (slot < 0) slot = i; continue; }
        if ((blo & ~0xFFFu) == base && bhi == 0 && (blo & 0xFF) == 1) { done = base; return; }   // already ours
    }
    if (slot < 0) return;                             // all taken by the firmware
    uint32_t mlo = (~(size - 1) & 0xFFFFF000u) | 0x800, mhi = bits > 32 ? (1u << (bits - 32)) - 1 : 0;
    uint32_t flags, cr0, dlo, dhi;
    // intel sdm 11.11.7.2: caches off and flushed, mtrrs off, change, then everything back on
    __asm__ volatile("pushf; pop %0; cli" : "=r"(flags));
    __asm__ volatile("mov %%cr0, %0" : "=r"(cr0));
    __asm__ volatile("mov %0, %%cr0; wbinvd" : : "r"((cr0 | (1u << 30)) & ~(1u << 29)) : "memory");
    rdmsr(0x2FF, &dlo, &dhi);
    wrmsr(0x2FF, dlo & ~0x800u, dhi);
    wrmsr(0x200 + 2 * (uint32_t)slot, base | 1, 0);   // type 1 = write-combining
    wrmsr(0x201 + 2 * (uint32_t)slot, mlo, mhi);
    wrmsr(0x2FF, dlo, dhi);
    __asm__ volatile("wbinvd; mov %0, %%cr0" : : "r"(cr0) : "memory");
    __asm__ volatile("push %0; popf" : : "r"(flags) : "memory", "cc");
    done = base;
}

static void mode_finish(int w, int h) {
    if (bfb) lfb_write_combine((uint32_t)bfb, (uint32_t)(bfb_pitch * bfb_h) * 4u);
    else lfb_write_combine((uint32_t)lfb, (uint32_t)(lfb_pitch * h) * 4u);
    gfx_w = w; gfx_h = h;
    gfx_clip_reset();
    for (int i = 0; i < w * h; i++) bb[i] = 0;
    cur_visible = 0;                                  // the old pointer pixels are gone with the old mode
    blit(0, 0, w, h);
}

int gfx_open(int w, int h) {
    if (is_open) return 1;
    if (bfb) {                                        // uefi: use the screen we were given, whatever w x h asked for
        for (int y = 0; y < bfb_h; y++) for (int x = 0; x < bfb_w; x++) bfb[y * bfb_pitch + x] = 0;
        // shortcut: screens bigger than the back buffer show a centred 1920x1080 window; grow gfx_max_* (and the mbr's bss window) to fill them
        w = bfb_w < gfx_max_w ? bfb_w : gfx_max_w;
        h = bfb_h < gfx_max_h ? bfb_h : gfx_max_h;
        lfb = bfb + ((bfb_h - h) / 2) * bfb_pitch + (bfb_w - w) / 2;
        lfb_pitch = bfb_pitch;
        sprites_build();
        is_open = 1;
        mode_finish(w, h);
        return 1;
    }
    uint32_t base = find_lfb();
    uint16_t id = base ? bga_read(bga_idx_id) : 0;
    use_vbe = id < 0xB0C0 || id > 0xB0CF;             // no bochs vbe: real hardware, try the video bios
    if (use_vbe) {
        if (!vbe_probe() || !gfx_mode_ok(w, h)) return 0;
        if (!vbe_set(w, h)) { int10(0x0003, 0, 0, 0, 0); return 0; }   // mode 3 = 80x25 text
        sprites_build();
        is_open = 1;
        mode_finish(w, h);
        return 1;
    }
    vram_probe();
    if (!gfx_mode_ok(w, h)) return 0;

    vga_regs_save();                                  // remember text mode
    vga_font_io(1);                                   // keep the text font safe
    if (!bga_set(w, h)) {
        bga_write(bga_idx_enable, 0);
        vga_regs_restore();
        vga_font_io(0);
        return 0;
    }

    lfb = (volatile uint32_t*)base;
    lfb_pitch = w;
    sprites_build();
    is_open = 1;
    mode_finish(w, h);
    return 1;
}

int gfx_set_mode(int w, int h) {
    if (!is_open) return 0;
    if (w == gfx_w && h == gfx_h) return 1;
    if (!gfx_mode_ok(w, h)) return 0;
    int ow = gfx_w, oh = gfx_h;
    if (!card_set(w, h)) {                            // refused: go back to what worked
        card_set(ow, oh);
        mode_finish(ow, oh);
        return 0;
    }
    mode_finish(w, h);
    return 1;
}

void gfx_close(void) {
    if (!is_open) return;
    is_open = 0;
    cur_visible = 0;
    if (bfb) { con_valid = 0; return; }              // the console repaints the whole screen next time
    if (use_vbe) { int10(0x0003, 0, 0, 0, 0); return; }   // the bios restores text mode and its font
    bga_write(bga_idx_enable, 0);
    vga_regs_restore();                               // text mode registers back
    vga_font_io(0);                                   // text font back in place
}

// ---------------------------------------------------------------- boot framebuffer + text console
int gfx_use_boot_fb(uint32_t magic, uint32_t info) {
    if (magic != 0x2BADB002u) return 0;               // our own mbr loader passes no boot info
    volatile uint32_t* mb = (volatile uint32_t*)info;
    volatile uint8_t* m8 = (volatile uint8_t*)info;
    if (!(mb[0] & (1u << 12))) return 0;              // no framebuffer info: real text mode
    if (mb[23] != 0 || m8[108] != 32 || m8[109] != 1) return 0;   // below 4 gb, 32 bpp, rgb
    // shortcut: assumes the usual x86 byte order (blue lowest); a firmware with red lowest shows swapped colours, check m8[110] then
    bfb = (volatile uint32_t*)mb[22];
    bfb_pitch = (int)(mb[24] / 4);
    bfb_w = (int)mb[25];
    bfb_h = (int)mb[26];
    con_valid = 0;
    return 1;
}

static const uint32_t vga_pal[16] = {
    0x000000, 0x0000AA, 0x00AA00, 0x00AAAA, 0xAA0000, 0xAA00AA, 0xAA5500, 0xAAAAAA,
    0x555555, 0x5555FF, 0x55FF55, 0x55FFFF, 0xFF5555, 0xFF55FF, 0xFFFF55, 0xFFFFFF,
};

// draws an 80x25 vga text buffer (char | attr << 8 cells), scaled up and centred.
// only cells that changed since the last call are redrawn.
void gfx_con_draw(const uint16_t* cells, int row, int col, int cursor_on) {
    static uint16_t drawn[80 * 25];
    static int last_cur = -1;
    if (!bfb || is_open) return;
    int s = bfb_w / 640 < bfb_h / 400 ? bfb_w / 640 : bfb_h / 400;
    if (s < 1) s = 1;
    int x0 = (bfb_w - 640 * s) / 2, y0 = (bfb_h - 400 * s) / 2;
    if (x0 < 0) x0 = 0;
    if (y0 < 0) y0 = 0;
    if (!con_valid) {
        for (int y = 0; y < bfb_h; y++) for (int x = 0; x < bfb_w; x++) bfb[y * bfb_pitch + x] = 0;
        last_cur = -1;
    }
    int cur = cursor_on ? row * 80 + col : -1;
    for (int i = 0; i < 80 * 25; i++) {
        if (con_valid && cells[i] == drawn[i] && (i == cur) == (i == last_cur)) continue;
        drawn[i] = cells[i];
        unsigned char ch = (unsigned char)(cells[i] & 0xFF);
        uint32_t fg = vga_pal[(cells[i] >> 8) & 15], bg = vga_pal[(cells[i] >> 12) & 15];
        const unsigned char* g = (ch >= 32 && ch <= 126) ? font8x16[ch - 32] : (const unsigned char*)0;
        volatile uint32_t* p = bfb + (y0 + (i / 80) * 16 * s) * bfb_pitch + x0 + (i % 80) * 8 * s;
        for (int y = 0; y < 16 * s; y++, p += bfb_pitch) {
            unsigned char bits = (i == cur && y / s >= 14) ? 0xFF : g ? g[y / s] : 0;   // underline cursor
            for (int x = 0; x < 8 * s; x++) p[x] = (bits & (0x80 >> (x / s))) ? fg : bg;
        }
    }
    last_cur = cur;
    con_valid = 1;
}

// ---------------------------------------------------------------- primitives
void gfx_fill(int x, int y, int w, int h, uint32_t c) {
    int x1 = x + w, y1 = y + h;
    if (x < cx0) x = cx0;
    if (y < cy0) y = cy0;
    if (x1 > cx1) x1 = cx1;
    if (y1 > cy1) y1 = cy1;
    if (x1 <= x || y1 <= y) return;
    for (int r = y; r < y1; r++) {
        uint32_t* p = bb + r * gfx_w + x;
        int n = x1 - x;
        __asm__ volatile("rep stosl" : "+D"(p), "+c"(n) : "a"(c) : "memory");
    }
}

// draws an sw x sh picture scaled (nearest pixel) to w x h at x, y
void gfx_image(int x, int y, int w, int h, const uint32_t* px, int sw, int sh) {
    int x0 = x < cx0 ? cx0 : x, y0 = y < cy0 ? cy0 : y, x1 = x + w > cx1 ? cx1 : x + w, y1 = y + h > cy1 ? cy1 : y + h;
    if (x1 <= x0 || y1 <= y0 || w <= 0 || h <= 0) return;
    for (int r = y0; r < y1; r++) {
        const uint32_t* src = px + (r - y) * sh / h * sw;
        uint32_t* d = bb + r * gfx_w;
        for (int c = x0; c < x1; c++) d[c] = src[(c - x) * sw / w];
    }
}

void gfx_hline(int x, int y, int w, uint32_t c) { gfx_fill(x, y, w, 1, c); }

void gfx_blit(int x, int y, int w, int h, const uint32_t* px, int stride) {
    int x0 = x < cx0 ? cx0 : x, y0 = y < cy0 ? cy0 : y, x1 = x + w > cx1 ? cx1 : x + w, y1 = y + h > cy1 ? cy1 : y + h;
    for (int r = y0; r < y1; r++) {
        const uint32_t* s = px + (r - y) * stride + (x0 - x);
        uint32_t* d = bb + r * gfx_w + x0;
        for (int i = 0; i < x1 - x0; i++) d[i] = s[i];
    }
}

uint32_t gfx_mix(uint32_t a, uint32_t b, int al) {
    uint32_t u = (uint32_t)al, v = 256 - u;
    return (((a & 0xFF00FFu) * v + (b & 0xFF00FFu) * u) >> 8 & 0xFF00FFu) | (((a & 0xFF00u) * v + (b & 0xFF00u) * u) >> 8 & 0xFF00u);
}

void gfx_blend(int x, int y, int w, int h, uint32_t c, int alpha) {
    int x0 = x < cx0 ? cx0 : x, y0 = y < cy0 ? cy0 : y, x1 = x + w > cx1 ? cx1 : x + w, y1 = y + h > cy1 ? cy1 : y + h;
    for (int r = y0; r < y1; r++)
        for (uint32_t* d = bb + r * gfx_w + x0, *e = d + (x1 - x0); d < e; d++) *d = gfx_mix(*d, c, alpha);
}

int gfx_isqrt(int v) {
    int r = 0;
    for (int b = 1 << 30; b; b >>= 2) if (r + b <= v) { v -= r + b; r = (r >> 1) + b; } else r >>= 1;
    return r;
}

// pixels a shape (1/16-pixel box x, y, w, h, grown by m) touches, cut to the clip; 0 if none
static int box16(int x, int y, int w, int h, int m, int* px0, int* py0, int* px1, int* py1) {
    *px0 = (x - m) >> 4; *py0 = (y - m) >> 4; *px1 = (x + w + m + 15) >> 4; *py1 = (y + h + m + 15) >> 4;
    if (*px0 < cx0) *px0 = cx0;
    if (*py0 < cy0) *py0 = cy0;
    if (*px1 > cx1) *px1 = cx1;
    if (*py1 > cy1) *py1 = cy1;
    return *px1 > *px0 && *py1 > *py0;
}
static void cover(int px, int py, int d, int soft, uint32_t c, int alpha) {   // d: distance outside the edge, 1/16 px
    int cov = (soft / 2 - d) * 256 / soft;
    if (cov <= 0) return;
    if (cov > 256) cov = 256;
    uint32_t* p = bb + py * gfx_w + px;
    *p = gfx_mix(*p, c, cov * alpha >> 8);
}

void gfx_rrect16(int x, int y, int w, int h, int r, uint32_t top, uint32_t bot, int alpha, int soft) {
    int px0, py0, px1, py1, hw = w / 2, hh = h / 2;
    if (r > hw) r = hw;
    if (r > hh) r = hh;
    if (!box16(x, y, w, h, soft, &px0, &py0, &px1, &py1)) return;
    for (int py = py0; py < py1; py++) {
        int fy = (py * 16 + 8 - y) * 256 / (h ? h : 1);
        uint32_t c = top == bot ? top : gfx_mix(top, bot, fy < 0 ? 0 : fy > 256 ? 256 : fy);
        int dy = py * 16 + 8 - (y + hh);
        dy = (dy < 0 ? -dy : dy) - (hh - r);
        for (int px = px0; px < px1; px++) {
            int dx = px * 16 + 8 - (x + hw);
            dx = (dx < 0 ? -dx : dx) - (hw - r);
            int d = dx > 0 && dy > 0 ? gfx_isqrt(dx * dx + dy * dy) - r : (dx > dy ? dx : dy) - r;
            cover(px, py, d, soft, c, alpha);
        }
    }
}

void gfx_ring16(int cx, int cy, int r, int t, uint32_t c, int alpha) {
    int px0, py0, px1, py1;
    if (!box16(cx - r, cy - r, 2 * r, 2 * r, t, &px0, &py0, &px1, &py1)) return;
    for (int py = py0; py < py1; py++)
        for (int px = px0; px < px1; px++) {
            int dx = px * 16 + 8 - cx, dy = py * 16 + 8 - cy, d = gfx_isqrt(dx * dx + dy * dy) - r;
            cover(px, py, (d < 0 ? -d : d) - t / 2, 16, c, alpha);
        }
}

void gfx_line16(int x0, int y0, int x1, int y1, int w, uint32_t c, int alpha) {
    int px0, py0, px1, py1, lx = x0 < x1 ? x0 : x1, ly = y0 < y1 ? y0 : y1;
    int bx = x1 - x0, by = y1 - y0, bb2 = bx * bx + by * by;
    if (!box16(lx, ly, x0 < x1 ? bx : -bx, y0 < y1 ? by : -by, w, &px0, &py0, &px1, &py1)) return;
    for (int py = py0; py < py1; py++)
        for (int px = px0; px < px1; px++) {
            int ax = px * 16 + 8 - x0, ay = py * 16 + 8 - y0;
            int t = bb2 ? (ax * bx + ay * by) * 256 / bb2 : 0;   // nearest point on the segment, 0..256
            if (t < 0) t = 0;
            if (t > 256) t = 256;
            int ex = ax - bx * t / 256, ey = ay - by * t / 256;
            cover(px, py, gfx_isqrt(ex * ex + ey * ey) - w / 2, 16, c, alpha);
        }
}

void gfx_mask(int x, int y, int w, int h, const uint8_t* m, int mw, int mh, uint32_t c, int alpha) {
    if (w <= 0 || h <= 0) return;
    int x0 = x < cx0 ? cx0 : x, y0 = y < cy0 ? cy0 : y, x1 = x + w > cx1 ? cx1 : x + w, y1 = y + h > cy1 ? cy1 : y + h;
    for (int r = y0; r < y1; r++) {
        int sy = ((r - y) * 2 + 1) * mh * 128 / h - 128;           // source position, 1/256 pixel
        if (sy < 0) sy = 0;
        int y_ = sy >> 8, fy = sy & 255, y2 = y_ + 1 < mh ? y_ + 1 : y_;
        for (int px = x0; px < x1; px++) {
            int sx = ((px - x) * 2 + 1) * mw * 128 / w - 128;
            if (sx < 0) sx = 0;
            int x_ = sx >> 8, fx = sx & 255, x2 = x_ + 1 < mw ? x_ + 1 : x_;
            int top = m[y_ * mw + x_] * (256 - fx) + m[y_ * mw + x2] * fx;          // bilinear
            int bot = m[y2 * mw + x_] * (256 - fx) + m[y2 * mw + x2] * fx;
            int cov = ((top >> 8) * (256 - fy) + (bot >> 8) * fy) >> 8;        // 0..255
            if (cov) bb[r * gfx_w + px] = gfx_mix(bb[r * gfx_w + px], c, (cov + (cov >> 7)) * alpha >> 8);
        }
    }
}
void gfx_vline(int x, int y, int h, uint32_t c) { gfx_fill(x, y, 1, h, c); }

void gfx_frame(int x, int y, int w, int h, uint32_t c) {
    gfx_hline(x, y, w, c);
    gfx_hline(x, y + h - 1, w, c);
    gfx_vline(x, y, h, c);
    gfx_vline(x + w - 1, y, h, c);
}

static void put(int x, int y, uint32_t c) {
    if (x >= cx0 && x < cx1 && y >= cy0 && y < cy1) bb[y * gfx_w + x] = c;
}

// bresenham
void gfx_line(int x0, int y0, int x1, int y1, uint32_t c) {
    int dx = x1 > x0 ? x1 - x0 : x0 - x1, sx = x0 < x1 ? 1 : -1;
    int dy = y1 > y0 ? y0 - y1 : y1 - y0, sy = y0 < y1 ? 1 : -1;   // dy is negative
    int err = dx + dy;
    for (;;) {
        put(x0, y0, c);
        if (x0 == x1 && y0 == y1) break;
        int e2 = 2 * err;
        if (e2 >= dy) { err += dy; x0 += sx; }
        if (e2 <= dx) { err += dx; y0 += sy; }
    }
}

void gfx_vgradient(int x, int y, int w, int h, uint32_t top, uint32_t bottom) {
    if (h <= 0) return;
    int r0 = (top >> 16) & 255, g0 = (top >> 8) & 255, b0 = top & 255;
    int r1 = (bottom >> 16) & 255, g1 = (bottom >> 8) & 255, b1 = bottom & 255;
    for (int i = 0; i < h; i++) {
        if (y + i < cy0 || y + i >= cy1) continue;
        int r = r0 + (r1 - r0) * i / h, g = g0 + (g1 - g0) * i / h, b = b0 + (b1 - b0) * i / h;
        gfx_fill(x, y + i, w, 1, (uint32_t)((r << 16) | (g << 8) | b));
    }
}

// light on the top + left, dark on the bottom + right
void gfx_bevel(int x, int y, int w, int h, uint32_t hi, uint32_t lo) {
    gfx_hline(x, y, w - 1, hi);
    gfx_vline(x, y, h - 1, hi);
    gfx_hline(x, y + h - 1, w, lo);
    gfx_vline(x + w - 1, y, h, lo);
}

// ---------------------------------------------------------------- text
static void draw_glyph(int x, int y, unsigned char ch, uint32_t fg, uint32_t bg, int scale) {
    if (x >= cx1 || y >= cy1 || x + 8 * scale <= cx0 || y + 16 * scale <= cy0) return;
    if (ch < 32 || ch > 126) ch = '?';
    const unsigned char* g = font8x16[ch - 32];
    if (scale == 1) {                                   // the common case, kept tight
        int c0 = x < cx0 ? cx0 - x : 0, c1 = x + 8 > cx1 ? cx1 - x : 8;
        for (int r = 0; r < 16; r++) {
            int py = y + r;
            if (py < cy0 || py >= cy1) continue;
            unsigned char bits = g[r];
            uint32_t* row = bb + py * gfx_w + x;
            if (bg == gfx_none) {
                if (!bits) continue;
                for (int c = c0; c < c1; c++) if (bits & (0x80 >> c)) row[c] = fg;
            } else {
                for (int c = c0; c < c1; c++) row[c] = (bits & (0x80 >> c)) ? fg : bg;
            }
        }
        return;
    }
    for (int r = 0; r < 16; r++) {
        unsigned char bits = g[r];
        for (int sy = 0; sy < scale; sy++) {
            int py = y + r * scale + sy;
            if (py < cy0 || py >= cy1) continue;
            uint32_t* row = bb + py * gfx_w;
            for (int c = 0; c < 8; c++) {
                uint32_t col = (bits & (0x80 >> c)) ? fg : bg;
                if (col == gfx_none) continue;
                for (int sx = 0; sx < scale; sx++) {
                    int px = x + c * scale + sx;
                    if (px >= cx0 && px < cx1) row[px] = col;
                }
            }
        }
    }
}

struct gglyph { short adv; signed char lb; unsigned char w; unsigned off; };
struct gfont { int h, base, first, n; const struct gglyph* g; const unsigned char* px; };
#include "font_data.h"
static const struct gfont* const fonts[] = { &F_ui, &F_bold, &F_mono, &F_med, &F_big, &F_w13, &F_w16, &F_w16b, &F_w19b, &F_w24b, &F_w30b, &F_wmono };

static const struct gglyph* glyph_of(const struct gfont* f, unsigned char ch) {
    int i = ch - f->first;
    if (i < 0 || i >= f->n) i = '?' - f->first;
    if (i < 0 || i >= f->n) i = 0;                    // the clock font has no '?'
    return &f->g[i];
}

// one glyph's coverage blended in fg, its cell's top-left at (x + bearing, top)
static void sglyph(const struct gfont* f, const struct gglyph* g, int x, int top, uint32_t fg) {
    x += g->lb;
    if (!g->w || x >= cx1 || top >= cy1 || x + g->w <= cx0 || top + f->h <= cy0) return;
    int c0 = x < cx0 ? cx0 - x : 0, c1 = x + g->w > cx1 ? cx1 - x : g->w;
    for (int r = 0; r < f->h; r++) {
        int py = top + r;
        if (py < cy0 || py >= cy1) continue;
        const unsigned char* src = f->px + g->off + r * g->w;
        uint32_t* row = bb + py * gfx_w + x;
        for (int c = c0; c < c1; c++) {
            int a = src[c];
            if (a) row[c] = a > 250 ? fg : gfx_mix(row[c], fg, a + (a >> 7));
        }
    }
}

int gfx_text_font(int font, int x, int y, const char* s, uint32_t fg) {
    const struct gfont* f = fonts[font];
    int pen = x * 64;                                 // advances add up in 1/64 px
    for (; *s; s++) {
        const struct gglyph* g = glyph_of(f, (unsigned char)*s);
        sglyph(f, g, (pen + 32) >> 6, y, fg);
        pen += g->adv;
    }
    return ((pen + 32) >> 6) - x;
}
int gfx_text_font_w(int font, const char* s) {
    const struct gfont* f = fonts[font];
    int w = 0;
    for (; *s; s++) w += glyph_of(f, (unsigned char)*s)->adv;
    return (w + 32) >> 6;
}
int gfx_font_h(int font) { return fonts[font]->h; }
int gfx_font_base(int font) { return fonts[font]->base; }
int gfx_adv(int font, uint8_t c) { return glyph_of(fonts[font], c)->adv; }
void gfx_char(int font, int pen, int y, uint8_t c, uint32_t fg, int ital) {
    const struct gfont* f = fonts[font];
    const struct gglyph* g = glyph_of(f, c);
    int x = (pen + 32) >> 6;
    if (!ital) { sglyph(f, g, x, y, fg); return; }
    for (int r = 0; r < f->h; ) {                     // in strips: a pixel further right every 5 rows up from the baseline
        int up = f->base - r, d = up > 0 ? (up + 4) / 5 : 0, e = r;
        while (e < f->h && (f->base - e > 0 ? (f->base - e + 4) / 5 : 0) == d) e++;
        gfx_clip_push(0, y + r, gfx_w, e - r);
        sglyph(f, g, x + d - 1, y, fg);
        gfx_clip_pop();
        r = e;
    }
}

void gfx_glyph(int x, int y, char ch, uint32_t fg, uint32_t bg) {
    if (bg != gfx_none) gfx_fill(x, y, 8, 16, bg);
    sglyph(&F_mono, glyph_of(&F_mono, (unsigned char)ch), x, y, fg);
}
int gfx_text_mono(int x, int y, const char* s, uint32_t fg, uint32_t bg) {
    int x0 = x;
    for (; *s; s++, x += 8) gfx_glyph(x, y, *s, fg, bg);
    return x - x0;
}

int gfx_text(int x, int y, const char* s, uint32_t fg, uint32_t bg) {
    if (bg != gfx_none) gfx_fill(x, y, gfx_text_w(s), 16, bg);
    return gfx_text_font(font_ui, x, y + 12 - F_ui.base, s, fg);   // baseline 12 px down, like the old font
}

int gfx_text_scaled(int x, int y, const char* s, uint32_t fg, int scale) {
    if (scale == 1) return gfx_text_mono(x, y, s, fg, gfx_none);   // normal size: the smooth mono font
    int x0 = x;
    for (; *s; s++, x += 8 * scale) draw_glyph(x, y, (unsigned char)*s, fg, gfx_none, scale);
    return x - x0;
}

int gfx_text_w(const char* s) { return gfx_text_font_w(font_ui, s); }
