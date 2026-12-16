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

int gfx_is_open(void) { return is_open; }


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

// part of a picture as big as the screen: into the back buffer, then onto the screen
void gfx_put(int x, int y, int w, int h, const uint32_t* px) {
    for (int r = y; r < y + h; r++) memcpy(bb + r * gfx_w + x, px + r * gfx_w + x, (uint32_t)w * 4);
    gfx_present(x, y, w, h);
}
