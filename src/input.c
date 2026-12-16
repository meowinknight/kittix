// input.c - ps/2 keyboard and mouse through the 8042 controller, irq driven.
//
// the shell polls the keyboard by hand with the irqs masked. the gui can't do
// that: a ps/2 mouse sends 3-byte packets up to 100 times a second and the
// controller only holds one byte, so polling once per timer tick would make the
// pointer crawl. instead, input_open() unmasks irq1 (keyboard) and irq12
// (mouse); the stubs in boot.s call ps2_irq(), which sorts every byte into
// a keyboard ring or a mouse ring using the "this came from the mouse" status bit.
// the main loop then drains the rings with input_key() / input_mouse().
#include "input.h"
#include "kernel.h"

extern void irq1_handler(void);    // boot.s
extern void irq12_handler(void);   // boot.s

static volatile uint8_t kring[256];
static volatile uint8_t mring[256];
static volatile uint8_t khead = 0, ktail = 0, mhead = 0, mtail = 0;
static int mouse_ok = 0;
static uint8_t saved_cfg = 0;
// ---- layouts. each string is the keys from the one under esc, row by row, then the one right of the left shift.
// a space: nothing there. shortcut: ascii only, letters with marks need wider key codes everywhere
static const struct { const char *name, *plain, *shift, *altgr; } layouts[] = {
    { "us", "`1234567890-=" "qwertyuiop[]" "asdfghjkl;'" "\\" "zxcvbnm,./" "\\",
            "~!@#$%^&*()_+" "QWERTYUIOP{}" "ASDFGHJKL:\"" "|" "ZXCVBNM<>?" "|", 0 },
    { "uk", "`1234567890-=" "qwertyuiop[]" "asdfghjkl;'" "#" "zxcvbnm,./" "\\",
            " !\" $%^&*()_+" "QWERTYUIOP{}" "ASDFGHJKL:@" "~" "ZXCVBNM<>?" "|", 0 },
    { "de", "^1234567890  " "qwertzuiop +" "asdfghjkl  " "#" "yxcvbnm,.-" "<",
            " !\" $%&/()=?`" "QWERTZUIOP *" "ASDFGHJKL  " "'" "YXCVBNM;:_" ">",
            "       {[]}\\ " "@          ~" "           " " " "          " "|" },
    { "fr", " & \"'(- _  )=" "azertyuiop^$" "qsdfghjklm " "*" "wxcvbn,;:!" "<",
            " 1234567890 +" "AZERTYUIOP  " "QSDFGHJKLM%" " " "WXCVBN?./ " ">",
            "  ~#{[|`\\^@]}" "            " "           " " " "          " " " },
    { "es", " 1234567890' " "qwertyuiop`+" "asdfghjkl  " " " "zxcvbnm,.-" "<",
            " !\" $%&/()=? " "QWERTYUIOP^*" "ASDFGHJKL  " " " "ZXCVBNM;:_" ">",
            "\\|@#~        " "          []" "          {" "}" "          " " " },
    { "dvorak", "`1234567890[]" "',.pyfgcrl/=" "aoeuidhtns-" "\\" ";qjkxbmwvz" "\\",
                "~!@#$%^&*(){}" "\"<>PYFGCRL?+" "AOEUIDHTNS_" "|" ":QJKXBMWVZ" "|", 0 },
};
const char keyboard_names[] = "us uk de fr es dvorak";
char kbd_map_altgr[128];
int kbd_has_altgr;
static int layout;
const char* keyboard_name(void) { return layouts[layout].name; }
int keyboard_set(const char* name) {
    static const uint8_t rows[][2] = { { 0x29, 1 }, { 0x02, 12 }, { 0x10, 12 }, { 0x1E, 11 }, { 0x2B, 1 }, { 0x2C, 10 }, { 0x56, 1 } };   // first make code, keys
    int n = 0;
    while (n < (int)(sizeof layouts / sizeof *layouts) && strcmp(layouts[n].name, name)) n++;
    if (n == (int)(sizeof layouts / sizeof *layouts)) return 0;
    layout = n;
    const char* a = layouts[n].altgr;
    kbd_has_altgr = a != 0;
    for (int r = 0, k = 0; r < 7; r++) for (int i = 0; i < rows[r][1]; i++, k++) {
        int c = rows[r][0] + i;
        kbd_map[c] = layouts[n].plain[k] == ' ' ? 0 : layouts[n].plain[k];
        kbd_map_shift[c] = layouts[n].shift[k] == ' ' ? 0 : layouts[n].shift[k];
        kbd_map_altgr[c] = !a || a[k] == ' ' ? 0 : a[k];
    }
    return 1;
}

static int altgr = 0;
static int e0 = 0, shift = 0, ctrl = 0, alt = 0;   // keyboard decoder state
int input_mods(void) { return (shift ? 16 : 0) | (ctrl ? 32 : 0); }
static int pk_n = 0, pk_len = 3;             // mouse packet decoder state; 4 bytes with a scroll wheel
static uint8_t pk[4];

// called from irq1 and irq12 (boot.s)
void ps2_irq(void) {
    for (int i = 0; i < 32; i++) {
        uint8_t st = inb(0x64);
        if (!(st & 1)) break;
        uint8_t b = inb(0x60);
        if (st & 0x20) {
            if ((uint8_t)(mhead + 1) != mtail) { mring[mhead] = b; mhead++; }
        } else {
            if ((uint8_t)(khead + 1) != ktail) { kring[khead] = b; khead++; }
        }
    }
}

// ---- 8042 helpers (only used while the irqs are masked) ----
static int wait_write(void) { for (int i = 0; i < 100000; i++) if (!(inb(0x64) & 2)) return 1; return 0; }
static int wait_read(void)  { for (int i = 0; i < 100000; i++) if (inb(0x64) & 1) return 1; return 0; }
static void ctl_cmd(uint8_t c)  { wait_write(); outb(0x64, c); }
static void ctl_data(uint8_t d) { wait_write(); outb(0x60, d); }
static void drain(void) { for (int i = 0; i < 64 && (inb(0x64) & 1); i++) inb(0x60); }

// sends a byte to the mouse, returns 1 if it answered with ack (0xfa)
static int mouse_cmd(uint8_t b) {
    ctl_cmd(0xD4);                 // "next byte goes to the aux device"
    ctl_data(b);
    if (!wait_read()) return 0;
    return inb(0x60) == 0xFA;
}

// usb devices feed the same rings, in ps/2 form (irqs are off or the caller is the main loop)
void input_feed_key(uint8_t b) { if ((uint8_t)(khead + 1) != ktail) { kring[khead] = b; khead++; } }

static void mbyte(uint8_t b) { if ((uint8_t)(mhead + 1) != mtail) { mring[mhead] = b; mhead++; } }
void input_feed_mouse(int dx, int dy, int buttons, int dz) {
    dy = -dy;                                      // ps/2 reports up as positive
    mbyte((uint8_t)(8 | (buttons & 7) | (dx < 0 ? 0x10 : 0) | (dy < 0 ? 0x20 : 0)));
    mbyte((uint8_t)dx);
    mbyte((uint8_t)dy);
    if (pk_len == 4) mbyte((uint8_t)dz);
}

int input_raw_key(void) {
    usb_poll();
    mtail = mhead;                                 // the shell has no pointer: drop mouse movement
    if (ktail == khead) return -1;
    uint8_t b = kring[ktail];
    ktail++;
    return b;
}

int input_open(void) {
    khead = ktail = mhead = mtail = 0;
    e0 = shift = ctrl = alt = altgr = 0;
    pk_n = 0;

    drain();
    ctl_cmd(0xA8);                                 // enable the aux (mouse) port
    ctl_cmd(0x20);                                 // read the controller config byte
    wait_read();
    saved_cfg = inb(0x60);
    uint8_t cfg = (uint8_t)((saved_cfg | 0x03) & ~0x30);   // irq1 + irq12 on, both clocks on
    ctl_cmd(0x60);
    ctl_data(cfg);

    mouse_ok = mouse_cmd(0xF6);                    // defaults: 100 samples/s, stream mode
    pk_len = 4;                                    // usb mice: we make the packets, wheel included
    if (mouse_ok) {                                // the intellimouse knock (rates 200, 100, 80) turns a wheel on
        static const uint8_t knock[6] = { 0xF3, 200, 0xF3, 100, 0xF3, 80 };
        for (int i = 0; i < 6; i++) mouse_cmd(knock[i]);
        int id = 0;
        if (mouse_cmd(0xF2) && wait_read()) id = inb(0x60);   // device id: 3 = it has a wheel
        pk_len = id == 3 ? 4 : 3;
        mouse_ok = mouse_cmd(0xF4);                // start sending packets
    }
    drain();

    idt_set_gate(33, (uint32_t)irq1_handler, get_cs(), 0x8E);
    idt_set_gate(44, (uint32_t)irq12_handler, get_cs(), 0x8E);
    outb(0x21, (uint8_t)(inb(0x21) & ~0x06));      // unmask irq1 + the slave cascade (irq2)
    outb(0xA1, (uint8_t)(inb(0xA1) & ~0x10));      // unmask irq12
    return mouse_ok || usb_has_mouse();
}

void input_close(void) {
    outb(0x21, 0xFE);                              // back to "timer only"
    outb(0xA1, 0xFF);
    if (mouse_ok) mouse_cmd(0xF5);                 // stop packets so the shell never sees them
    ctl_cmd(0x60);
    ctl_data(saved_cfg);
    ctl_cmd(0xA7);                                 // disable the aux port again
    drain();
    mouse_ok = 0;
}

// non-blocking keyboard decode. 0 = nothing; otherwise ascii, KEY_*, wk_*.
int input_key(void) {
    usb_poll();
    while (ktail != khead) {
        uint8_t sc = kring[ktail];
        ktail++;
        if (sc == 0xE0) { e0 = 1; continue; }
        int ext = e0;
        e0 = 0;
        int release = sc & 0x80;
        uint8_t mk = sc & 0x7F;

        if (mk == 0x1D) { ctrl = !release; continue; }
        if (mk == 0x38 && ext && kbd_has_altgr) { altgr = !release; continue; }
        if (mk == 0x38) { int was = alt; alt = !release; if (was && release) return wk_alt_up; continue; }
        if (alt && !release && mk == 0x0F) return wk_alt_tab;
        if (!ext && (mk == 0x2A || mk == 0x36)) { shift = !release; continue; }
        if (release) continue;

        if (ext) {
            switch (mk) {
                case 0x4B: return shift ? wk_shift(KEY_LEFT) : KEY_LEFT;
                case 0x4D: return shift ? wk_shift(KEY_RIGHT) : KEY_RIGHT;
                case 0x48: return shift ? wk_shift(KEY_UP) : KEY_UP;
                case 0x50: return shift ? wk_shift(KEY_DOWN) : KEY_DOWN;
                case 0x53: return KEY_DEL;
                case 0x47: return shift ? wk_shift(KEY_HOME) : KEY_HOME;
                case 0x4F: return shift ? wk_shift(KEY_END) : KEY_END;
                case 0x49: return shift ? wk_shift(KEY_PGUP) : KEY_PGUP;
                case 0x51: return shift ? wk_shift(KEY_PGDN) : KEY_PGDN;
                case 0x37: return wk_print + (shift ? 1 : alt ? 2 : 0);
                default: continue;
            }
        }
        if (mk == 0x54) return wk_print + 2;       // alt + print screen has a code of its own
        if (mk >= 0x3B && mk <= 0x44) {            // f1..f10
            int n = 1 + (mk - 0x3B);
            if (n <= 4 && ctrl) return wk_cf(n);
            if (n <= 4 && shift) return wk_sf(n);
            return wk_f(n);
        }
        if (mk == 0x57) return wk_f(11);
        if (mk == 0x58) return wk_f(12);
        if (ctrl && mk == 0x0F) return wk_ctrl_tab;
        if (ctrl && alt && kbd_map[mk] >= 'a' && kbd_map[mk] <= 'z') return wk_ca(kbd_map[mk]);
        if (ctrl && mk == 0x1F) return wk_ctrl_s;
        if (mk == 0x3A) { caps_lock = !caps_lock; continue; }
        if (ctrl && kbd_map[mk] >= 'a' && kbd_map[mk] <= 'z') return wk_ctrl(kbd_map[mk]);
        char c = altgr ? kbd_map_altgr[mk] : shift ? kbd_map_shift[mk] : kbd_map[mk];
        if (caps_lock && ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z'))) c ^= 0x20;
        if (c) return (unsigned char)c;
    }
    return 0;
}

// non-blocking mouse decode: stitches bytes into 3-byte packets
int input_mouse(struct mouse_evt* e) {
    while (mtail != mhead) {
        uint8_t b = mring[mtail];
        mtail++;
        if (pk_n == 0 && !(b & 8)) continue;       // bit 3 is always set in a packet's first byte: resync
        pk[pk_n++] = b;
        if (pk_n < pk_len) continue;
        pk_n = 0;
        if (pk[0] & 0xC0) continue;                // x/y overflow: throw the packet away
        int dx = (int)pk[1] - (int)((pk[0] << 4) & 0x100);   // 9-bit two's complement
        int dy = (int)pk[2] - (int)((pk[0] << 3) & 0x100);
        e->dx = dx;
        e->dy = -dy;                               // the mouse reports up as positive
        e->buttons = pk[0] & 7;
        e->dz = pk_len == 4 ? (signed char)pk[3] : 0;
        return 1;
    }
    return 0;
}
