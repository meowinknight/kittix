// usb.c - usb keyboards and mice through xhci (every pc since ~2015 has only usb).
//
// at boot usb_init() takes each xhci controller over from the firmware, resets it, and walks
// the root ports and any usb 2 hubs behind them. every interface that speaks the hid "boot"
// keyboard or mouse protocol gets an interrupt endpoint; usb_poll() collects its reports and
// turns them into what a ps/2 device would have sent: set-1 scancodes and 3-byte mouse
// packets, fed into input.c's queues. so the shell and the desktop need no usb knowledge.
//
// kept small on purpose: polling (no interrupts), devices must be plugged in at boot,
// usb 3 hubs are skipped (keyboards and mice only ever sit on their usb 2 half),
// key repeat done here (usb keyboards don't repeat by themselves), caps lock led only. the cpu runs without paging, so dma addresses are
// plain pointers into a static pool.
#include "kernel.h"
#include "input.h"

// ---------------------------------------------------------------- dma memory
static uint8_t pool[2 * 1024 * 1024] __attribute__((aligned(4096)));
static uint32_t pool_used = 0;

static void* dma_alloc(uint32_t size, uint32_t align) {
    uint32_t at = (pool_used + align - 1) & ~(align - 1);
    if (at + size > sizeof pool) return (void*)0;
    pool_used = at + size;
    return pool + at;                                 // the pool is bss: already zero
}

static void msleep(uint32_t ms) { for (uint32_t t0 = pit_ticks; pit_ticks - t0 < ms / (1000 / PIT_HZ) + 1;) {} }

// ---------------------------------------------------------------- rings
struct Ring { volatile uint32_t* trb; int idx, cycle, n; };

static int ring_init(struct Ring* r, int n) {
    r->trb = (volatile uint32_t*)dma_alloc((uint32_t)n * 16, 64);
    if (!r->trb) return 0;
    r->n = n; r->idx = 0; r->cycle = 1;
    return 1;
}

// writes one trb (cycle bit last) and returns its address
static uint32_t ring_push(struct Ring* r, uint32_t p0, uint32_t p1, uint32_t st, uint32_t ctl) {
    volatile uint32_t* t = r->trb + r->idx * 4;
    t[0] = p0; t[1] = p1; t[2] = st;
    t[3] = (ctl & ~1u) | (uint32_t)r->cycle;
    uint32_t at = (uint32_t)t;
    if (++r->idx == r->n - 1) {                      // last slot: link back to the start, flip cycle
        volatile uint32_t* l = r->trb + (r->n - 1) * 4;
        l[0] = (uint32_t)r->trb; l[1] = 0; l[2] = 0;
        l[3] = (6u << 10) | 2u | (uint32_t)r->cycle;
        r->idx = 0; r->cycle ^= 1;
    }
    return at;
}

// ---------------------------------------------------------------- controller + device state
struct Hc {
    volatile uint8_t *cap, *op, *rt, *db;
    uint32_t csz;                                     // context size: 32 or 64 bytes
    int max_slots, max_ports;
    volatile unsigned long long* dcbaa;
    struct Ring cmd;
    volatile uint32_t* evt; int eidx, ecycle;
    volatile int cmd_done; uint32_t cmd_trb, cmd_cc, cmd_slot;
};

enum { K_OTHER, K_KBD, K_MOUSE, K_RAW };   // raw: a non-boot hid interface, polled but unused (see hid_setup)
#define MAX_EPS 6

struct Dev {
    struct Hc* hc;
    int slot, speed, root_port, depth;
    uint32_t route, tt;                               // tt: slot-context dword 2 (tt hub slot + port)
    uint8_t* in; uint8_t* out;                        // input / output device contexts
    struct Ring ep0;
    uint8_t* buf;                                     // 512-byte dma buffer for control transfers
    volatile int xfer_done; uint32_t xfer_cc;
    int neps;
    struct { int dci, kind, mps, halted, errors, iface; struct Ring ring; uint8_t* data; uint8_t prev[8]; } ep[MAX_EPS];
};

#define MAX_HC 4
#define MAX_DEV 16
static struct Hc hcs[MAX_HC];
static int hc_count = 0;
static struct Dev devs[MAX_DEV];
static int dev_count = 0;
static int kbd_count = 0, mouse_count = 0;

static uint32_t r32(volatile uint8_t* b, uint32_t o) { return *(volatile uint32_t*)(b + o); }
static void w32(volatile uint8_t* b, uint32_t o, uint32_t v) { *(volatile uint32_t*)(b + o) = v; }
static void w64(volatile uint8_t* b, uint32_t o, uint32_t lo) { w32(b, o, lo); w32(b, o + 4, 0); }

static uint32_t* ctx(struct Dev* d, uint8_t* base, int i) { return (uint32_t*)(base + (uint32_t)i * d->hc->csz); }

// ---------------------------------------------------------------- hid reports -> ps/2
// hid usage (0x04..0x64) -> set-1 make code; 0x100 = needs the 0xe0 prefix
static const uint16_t hid2set1[0x65] = {
    [0x04] = 0x1E, 0x30, 0x2E, 0x20, 0x12, 0x21, 0x22, 0x23, 0x17, 0x24, 0x25, 0x26, 0x32, 0x31,
    0x18, 0x19, 0x10, 0x13, 0x1F, 0x14, 0x16, 0x2F, 0x11, 0x2D, 0x15, 0x2C,          // a..z
    [0x1E] = 0x02, 0x03, 0x04, 0x05, 0x06, 0x07, 0x08, 0x09, 0x0A, 0x0B,              // 1..0
    [0x28] = 0x1C, 0x01, 0x0E, 0x0F, 0x39, 0x0C, 0x0D, 0x1A, 0x1B, 0x2B, 0x2B, 0x27, 0x28, 0x29,
    0x33, 0x34, 0x35, 0x3A,                                                            // enter .. caps
    [0x3A] = 0x3B, 0x3C, 0x3D, 0x3E, 0x3F, 0x40, 0x41, 0x42, 0x43, 0x44, 0x57, 0x58,  // f1..f12
    [0x46] = 0x137, 0x46, [0x49] = 0x152, 0x147, 0x149, 0x153, 0x14F, 0x151, 0x14D, 0x14B, 0x150, 0x148,
    0x45, 0x135, 0x37, 0x4A, 0x4E, 0x11C, 0x4F, 0x50, 0x51, 0x4B, 0x4C, 0x4D, 0x47, 0x48, 0x49,
    0x52, 0x53, 0x56,                                                                  // keypad
};
static const uint16_t mod2set1[8] = { 0x1D, 0x2A, 0x38, 0x15B, 0x11D, 0x36, 0x138, 0x15C };

static void emit(uint16_t code, int release) {
    if (!code) return;
    if (code & 0x100) input_feed_key(0xE0);
    input_feed_key((uint8_t)((code & 0x7F) | (release ? 0x80 : 0)));
}

// held key repeats like a ps/2 keyboard: after 500 ms, then ~33 times a second
static uint8_t rep_key = 0;
static uint32_t rep_at = 0;

static int has_key(const uint8_t* r, uint8_t k) { for (int i = 2; i < 8; i++) if (r[i] == k) return 1; return 0; }

static void kbd_report(uint8_t* prev, const uint8_t* r) {
    if (r[2] == 0x01) return;                         // phantom state (too many keys): ignore
    for (int b = 0; b < 8; b++)
        if (((prev[0] ^ r[0]) >> b) & 1) emit(mod2set1[b], !((r[0] >> b) & 1));
    for (int i = 2; i < 8; i++) if (prev[i] > 3 && prev[i] < 0x65 && !has_key(r, prev[i])) {
        emit(hid2set1[prev[i]], 1);
        if (prev[i] == rep_key) rep_key = 0;
    }
    for (int i = 2; i < 8; i++) if (r[i] > 3 && r[i] < 0x65 && !has_key(prev, r[i])) {
        emit(hid2set1[r[i]], 0);
        if (r[i] != 0x39 && r[i] != 0x47 && r[i] != 0x53) { rep_key = r[i]; rep_at = pit_ticks + PIT_HZ / 2; }   // not the locks
    }
    memcpy(prev, r, 8);
}

// ---------------------------------------------------------------- events
// each ring slot has its own 64-byte buffer, so several requests can be in flight: the controller
// keeps polling the device while we're busy drawing, and no report waits for us to wake up
#define INFLIGHT 8
static void queue_report(struct Dev* d, int e) {
    struct Ring* r = &d->ep[e].ring;
    ring_push(r, (uint32_t)(d->ep[e].data + r->idx * 64), 0, (uint32_t)d->ep[e].mps, (1u << 10) | (1u << 5) | (1u << 2));
    w32(d->hc->db, (uint32_t)d->slot * 4, (uint32_t)d->ep[e].dci);
}
static void queue_reports(struct Dev* d, int e) { for (int i = 0; i < INFLIGHT; i++) queue_report(d, e); }

static void on_transfer(struct Hc* h, const uint32_t* ev) {
    int slot = (int)(ev[3] >> 24), dci = (int)((ev[3] >> 16) & 0x1F);
    uint32_t cc = ev[2] >> 24;
    for (int i = 0; i < dev_count; i++) {
        struct Dev* d = &devs[i];
        if (d->hc != h || d->slot != slot) continue;
        if (dci == 1) { d->xfer_cc = cc; d->xfer_done = 1; return; }
        for (int e = 0; e < d->neps; e++) {
            if (d->ep[e].dci != dci) continue;
            if (cc == 1 || cc == 13) {                // success / short packet
                uint8_t* r = d->ep[e].data + ((ev[0] - (uint32_t)d->ep[e].ring.trb) / 16) * 64;   // the slot that completed
                if (d->ep[e].kind == K_KBD) kbd_report(d->ep[e].prev, r);
                else if (d->ep[e].kind == K_MOUSE)   // a 4th byte, when sent, is the wheel (+ = away from you)
                    input_feed_mouse((signed char)r[1], (signed char)r[2], r[0] & 7, d->ep[e].mps - (int)(ev[2] & 0xFFFFFF) >= 4 ? -(signed char)r[3] : 0);
                queue_report(d, e);                   // keep one request always pending
            } else d->ep[e].halted = 1;               // usb_poll() resets the endpoint (can't nest commands here)
            return;
        }
    }
}

static void drain_events(struct Hc* h) {
    while (1) {
        volatile uint32_t* e = h->evt + h->eidx * 4;
        if ((e[3] & 1) != (uint32_t)h->ecycle) return;
        uint32_t ev[4] = { e[0], e[1], e[2], e[3] };
        if (++h->eidx == 256) { h->eidx = 0; h->ecycle ^= 1; }
        w64(h->rt, 0x38, (uint32_t)(h->evt + h->eidx * 4) | 8u);   // erdp, clear "event handler busy"
        uint32_t type = (ev[3] >> 10) & 0x3F;
        if (type == 32) on_transfer(h, ev);
        else if (type == 33 && ev[0] == h->cmd_trb) { h->cmd_cc = ev[2] >> 24; h->cmd_slot = ev[3] >> 24; h->cmd_done = 1; }
    }
}

// runs a command trb, returns its completion code (1 = success, 0 = timeout)
static uint32_t command(struct Hc* h, uint32_t p0, uint32_t ctl) {
    h->cmd_done = 0;
    h->cmd_trb = ring_push(&h->cmd, p0, 0, 0, ctl);
    w32(h->db, 0, 0);
    for (uint32_t t0 = pit_ticks; !h->cmd_done; ) { drain_events(h); if (pit_ticks - t0 > PIT_HZ) return 0; }
    return h->cmd_cc;
}

// a stall or transfer error halts an endpoint until software resets it and moves its
// dequeue pointer past the failed transfer
static void ep_reset(struct Dev* d, int dci, struct Ring* r) {
    uint32_t id = ((uint32_t)d->slot << 24) | ((uint32_t)dci << 16);
    command(d->hc, 0, (14u << 10) | id);                                      // reset endpoint
    command(d->hc, (uint32_t)(r->trb + r->idx * 4) | (uint32_t)r->cycle, (16u << 10) | id);   // set tr dequeue
}

static int control(struct Dev* d, uint8_t type, uint8_t req, uint16_t value, uint16_t index, uint16_t len);

void usb_poll(void) {
    static int leds_sent = 0;
    for (int i = 0; i < hc_count; i++) drain_events(&hcs[i]);
    if (rep_key && (int)(pit_ticks - rep_at) >= 0) { emit(hid2set1[rep_key], 0); rep_at = pit_ticks + 3; }
    int leds = caps_lock ? 2 : 0;                     // boot keyboard output report: bit 1 = caps lock
    if (leds != leds_sent) {
        leds_sent = leds;
        for (int i = 0; i < dev_count; i++)
            for (int e = 0; e < devs[i].neps; e++)
                if (devs[i].ep[e].kind == K_KBD) {
                    devs[i].buf[0] = (uint8_t)leds;
                    control(&devs[i], 0x21, 0x09, 0x0200, (uint16_t)devs[i].ep[e].iface, 1);   // set_report
                }
    }
    for (int i = 0; i < dev_count; i++)
        for (int e = 0; e < devs[i].neps; e++) {
            if (!devs[i].ep[e].halted || devs[i].ep[e].errors > 50) continue;   // > 50: unplugged, stop trying
            devs[i].ep[e].halted = 0;
            devs[i].ep[e].errors++;
            ep_reset(&devs[i], devs[i].ep[e].dci, &devs[i].ep[e].ring);   // skips the requests still queued
            queue_reports(&devs[i], e);
        }
}

// control transfer on ep0 through d->buf. 1 = ok
static int control(struct Dev* d, uint8_t type, uint8_t req, uint16_t value, uint16_t index, uint16_t len) {
    int in = type & 0x80;
    uint32_t trt = len ? (in ? 3u : 2u) : 0u;
    ring_push(&d->ep0, (uint32_t)type | ((uint32_t)req << 8) | ((uint32_t)value << 16), (uint32_t)index | ((uint32_t)len << 16),
              8, (2u << 10) | (1u << 6) | (trt << 16));
    if (len) ring_push(&d->ep0, (uint32_t)d->buf, 0, len, (3u << 10) | (in ? 1u << 16 : 0));
    ring_push(&d->ep0, 0, 0, 0, (4u << 10) | (1u << 5) | ((len && in) ? 0 : 1u << 16));
    d->xfer_done = 0;
    w32(d->hc->db, (uint32_t)d->slot * 4, 1);
    for (uint32_t t0 = pit_ticks; !d->xfer_done; ) { drain_events(d->hc); if (pit_ticks - t0 > PIT_HZ) return 0; }
    if (d->xfer_cc == 6) ep_reset(d, 1, &d->ep0);    // stall: the device refused; keep ep0 usable
    return d->xfer_cc == 1 || d->xfer_cc == 13;
}

// ---------------------------------------------------------------- boot log
static void log_port(int root_port, uint32_t route, int depth) {
    print("usb:   port ");
    print_uint((uint32_t)root_port);
    for (int i = 0; i < depth; i++) { print("."); print_uint((route >> (4 * i)) & 0xF); }
    print(": ");
}
static void log_dev(struct Dev* d, const char* what) {
    static const char* sp[] = { "?", "full", "low", "high", "super", "super+", "super+", "super+" };
    log_port(d->root_port, d->route, d->depth);
    print(sp[d->speed & 7]); print(" speed, "); print(what); print("\n");
}

// ---------------------------------------------------------------- enumeration
static void attach(struct Hc* h, int speed, int root_port, uint32_t route, int depth, uint32_t tt);

static void slot_ctx(struct Dev* d, uint32_t* s, int entries, int hub, int ports, int ttt) {
    s[0] = d->route | ((uint32_t)d->speed << 20) | ((uint32_t)hub << 26) | ((uint32_t)entries << 27);
    s[1] = ((uint32_t)d->root_port << 16) | ((uint32_t)ports << 24);
    s[2] = d->tt | ((uint32_t)ttt << 16);
    s[3] = 0;
}

static void hub_setup(struct Dev* d) {
    struct Hc* h = d->hc;
    if (d->speed >= 4 || d->depth >= 4) { log_dev(d, "usb 3 hub (skipped)"); return; }   // its usb 2 twin has the keyboards
    if (!control(d, 0xA0, 6, 0x2900, 0, 9)) { log_dev(d, "hub, FAILED: hub descriptor"); return; }
    int ports = d->buf[2], ttt = (d->buf[3] >> 5) & 3;
    uint32_t pgood = (uint32_t)d->buf[5] * 2 + 100;
    // tell the controller this slot is a hub, so it can do split transactions for slower devices
    memset(d->in, 0, 33 * h->csz);
    ctx(d, d->in, 0)[1] = 1;                          // add the slot context
    slot_ctx(d, ctx(d, d->in, 1), 1, 1, ports, ttt);
    uint32_t cc = command(h, (uint32_t)d->in, (12u << 10) | ((uint32_t)d->slot << 24));   // configure endpoint
    log_dev(d, cc == 1 ? "hub" : "hub, FAILED: configure (split transfers will fail)");

    for (int p = 1; p <= ports; p++) control(d, 0x23, 3, 8, (uint16_t)p, 0);   // set_feature(port_power)
    msleep(pgood);
    for (int p = 1; p <= ports && p <= 15; p++) {
        if (!control(d, 0xA3, 0, 0, (uint16_t)p, 4) || !(d->buf[0] & 1)) continue;   // connected?
        control(d, 0x23, 3, 4, (uint16_t)p, 0);       // set_feature(port_reset)
        int ok = 0;
        for (int t = 0; t < 50 && !ok; t++) {
            msleep(10);
            ok = control(d, 0xA3, 0, 0, (uint16_t)p, 4) && !(d->buf[0] & 0x10) && (d->buf[0] & 2);
        }
        uint16_t st = (uint16_t)(d->buf[0] | (d->buf[1] << 8));
        control(d, 0x23, 1, 20, (uint16_t)p, 0);      // clear c_port_reset
        control(d, 0x23, 1, 16, (uint16_t)p, 0);      // clear c_port_connection
        if (!ok) { log_port(d->root_port, d->route | ((uint32_t)p << (4 * d->depth)), d->depth + 1); print("FAILED: hub port reset\n"); continue; }
        msleep(20);
        int speed = (st & 0x200) ? 2 : (st & 0x400) ? 3 : 1;   // low / high / full
        uint32_t tt = d->tt;                          // behind a full-speed hub: inherit its translator
        if (d->speed == 3 && speed < 3) tt = (uint32_t)d->slot | ((uint32_t)p << 8);
        attach(h, speed, d->root_port, d->route | ((uint32_t)p << (4 * d->depth)), d->depth + 1, tt);
    }
}

// finds boot keyboard / mouse interfaces in the configuration descriptor and starts them
static void hid_setup(struct Dev* d, int total, int cfg) {
    struct Hc* h = d->hc;
    uint8_t* c = d->buf;
    int iface = -1, kind = K_OTHER, max_dci = 1;
    int ifaces[MAX_EPS];
    memset(d->in, 0, 33 * h->csz);
    for (int i = 0; i + 2 <= total && c[i] >= 2 && i + c[i] <= total; i += c[i]) {
        if (c[i + 1] == 4) {                          // interface: hid (3), boot (1), keyboard (1) / mouse (2)
            iface = c[i + 2];
            kind = c[i + 5] != 3 ? K_OTHER : (c[i + 6] == 1 && c[i + 7] == 1) ? K_KBD : (c[i + 6] == 1 && c[i + 7] == 2) ? K_MOUSE : K_RAW;
        } else if (c[i + 1] == 5 && kind != K_OTHER && d->neps < MAX_EPS && (c[i + 2] & 0x80) && (c[i + 3] & 3) == 3) {
            int e = d->neps, dci = (c[i + 2] & 0xF) * 2 + 1, mps = (c[i + 4] | (c[i + 5] << 8)) & 0x7FF, iv = c[i + 6];
            if (mps > 64) mps = 64;
            if (!ring_init(&d->ep[e].ring, 16) || !(d->ep[e].data = (uint8_t*)dma_alloc(16 * 64, 64))) return;
            d->ep[e].dci = dci; d->ep[e].kind = kind; d->ep[e].mps = mps;
            memset(d->ep[e].prev, 0, 8);
            // interval: full/low speed give frames (ms), high speed gives 2^(n-1) microframes
            int exp = 3;
            if (d->speed >= 3) exp = iv ? iv - 1 : 0;
            else while (exp < 10 && (1 << (exp + 1)) <= iv * 8) exp++;
            uint32_t* ep = ctx(d, d->in, dci + 1);
            ep[0] = (uint32_t)exp << 16;
            ep[1] = (3u << 1) | (7u << 3) | ((uint32_t)mps << 16);   // 3 retries, interrupt in
            ep[2] = (uint32_t)d->ep[e].ring.trb | 1; ep[3] = 0;
            ep[4] = (uint32_t)mps | ((uint32_t)mps << 16);
            ctx(d, d->in, 0)[1] |= 1u << dci;
            if (dci > max_dci) max_dci = dci;
            ifaces[e] = iface;
            d->ep[e].iface = iface;
            d->neps++;
            kind = K_OTHER;                           // one endpoint per interface
        }
    }
    if (!d->neps) { log_dev(d, "not a keyboard/mouse (ignored)"); return; }
    ctx(d, d->in, 0)[1] |= 1;
    slot_ctx(d, ctx(d, d->in, 1), max_dci, 0, 0, 0);
    if (command(h, (uint32_t)d->in, (12u << 10) | ((uint32_t)d->slot << 24)) != 1) { d->neps = 0; log_dev(d, "FAILED: configure endpoints"); return; }
    // interfaces only exist once the device is configured: class requests before this get refused
    if (!control(d, 0x00, 9, (uint16_t)cfg, 0, 0)) { d->neps = 0; log_dev(d, "FAILED: set configuration"); return; }
    int nk = 0, nm = 0;
    for (int e = 0; e < d->neps; e++) {
        // windows and linux read every interface's report descriptor and poll every endpoint; your keyboard
        // (1a2c:9b03) stayed silent until that was done, so the non-boot interfaces are kept running too
        control(d, 0x81, 6, 0x2200, (uint16_t)ifaces[e], 512);
        if (d->ep[e].kind != K_RAW) {
            control(d, 0x21, 0x0B, 0, (uint16_t)ifaces[e], 0);   // set_protocol(boot)
            control(d, 0x21, 0x0A, 0, (uint16_t)ifaces[e], 0);   // set_idle(0): report only on change
        }
        if (d->ep[e].kind == K_KBD) {                    // set_report: leds off (some keyboards wait for it too)
            d->buf[0] = 0;
            control(d, 0x21, 0x09, 0x0200, (uint16_t)ifaces[e], 1);
        }
        if (d->ep[e].kind == K_KBD) nk++; else if (d->ep[e].kind == K_MOUSE) nm++;
        queue_reports(d, e);
    }
    kbd_count += nk; mouse_count += nm;
    log_dev(d, nk && nm ? "keyboard + mouse" : nk ? "keyboard" : nm ? "mouse" : "other hid (ignored)");
}

static void attach(struct Hc* h, int speed, int root_port, uint32_t route, int depth, uint32_t tt) {
    if (dev_count >= MAX_DEV) { log_port(root_port, route, depth); print("FAILED: too many devices\n"); return; }
    if (command(h, 0, 9u << 10) != 1) { log_port(root_port, route, depth); print("FAILED: enable slot\n"); return; }
    struct Dev* d = &devs[dev_count];
    memset(d, 0, sizeof *d);
    d->hc = h; d->slot = (int)h->cmd_slot; d->speed = speed; d->root_port = root_port;
    d->route = route; d->depth = depth; d->tt = tt;
    d->in = (uint8_t*)dma_alloc(33 * h->csz, 64);
    d->out = (uint8_t*)dma_alloc(32 * h->csz, 64);
    d->buf = (uint8_t*)dma_alloc(512, 64);
    if (!d->in || !d->out || !d->buf || !ring_init(&d->ep0, 32)) { log_dev(d, "FAILED: out of dma memory"); return; }
    h->dcbaa[d->slot] = (uint32_t)d->out;
    dev_count++;

    int mps0 = speed == 4 ? 512 : speed == 3 ? 64 : 8;
    ctx(d, d->in, 0)[1] = 3;                          // add slot + ep0
    slot_ctx(d, ctx(d, d->in, 1), 1, 0, 0, 0);
    uint32_t* ep0 = ctx(d, d->in, 2);
    ep0[1] = (3u << 1) | (4u << 3) | ((uint32_t)mps0 << 16);   // control endpoint
    ep0[2] = (uint32_t)d->ep0.trb | 1; ep0[3] = 0; ep0[4] = 8;
    uint32_t cc = command(h, (uint32_t)d->in, (11u << 10) | ((uint32_t)d->slot << 24));   // address device
    if (cc != 1) { log_dev(d, cc == 4 ? "FAILED: address device (transaction error)" : cc == 0 ? "FAILED: address device (timeout)" : "FAILED: address device"); return; }
    msleep(10);

    if (!control(d, 0x80, 6, 0x0100, 0, 8)) { log_dev(d, "FAILED: device descriptor"); return; }   // first 8 bytes
    if (speed < 3 && d->buf[7] != mps0 && d->buf[7]) {
        ep0[1] = (3u << 1) | (4u << 3) | ((uint32_t)d->buf[7] << 16);
        ctx(d, d->in, 0)[1] = 2;
        command(h, (uint32_t)d->in, (13u << 10) | ((uint32_t)d->slot << 24));   // evaluate context
    }
    if (!control(d, 0x80, 6, 0x0100, 0, 18)) { log_dev(d, "FAILED: full device descriptor"); return; }
    int dev_class = d->buf[4];
    if (!control(d, 0x80, 6, 0x0200, 0, 9)) { log_dev(d, "FAILED: config descriptor"); return; }   // header
    int total = d->buf[2] | (d->buf[3] << 8), cfg = d->buf[5];
    if (total > 512) total = 512;
    if (!control(d, 0x80, 6, 0x0200, 0, (uint16_t)total)) { log_dev(d, "FAILED: full config descriptor"); return; }
    if (dev_class == 9) {
        if (!control(d, 0x00, 9, (uint16_t)cfg, 0, 0)) { log_dev(d, "hub, FAILED: set configuration"); return; }
        hub_setup(d);
        return;
    }
    hid_setup(d, total, cfg);
}

// ---------------------------------------------------------------- controller bring-up
static const char* hc_init(int bus, int dev, int fn) {
    if (hc_count >= MAX_HC) return "too many controllers";
    pci_w32(bus, dev, fn, 4, pci_r32(bus, dev, fn, 4) | 0x6);   // memory space + bus master
    uint32_t bar0 = pci_r32(bus, dev, fn, 0x10);
    if ((bar0 & 0x6) == 0x4 && pci_r32(bus, dev, fn, 0x14) != 0) return "registers above 4 GB";
    struct Hc* h = &hcs[hc_count];
    memset(h, 0, sizeof *h);
    h->cap = (volatile uint8_t*)(bar0 & ~0xFu);
    h->op = h->cap + (r32(h->cap, 0) & 0xFF);
    h->rt = h->cap + (r32(h->cap, 0x18) & ~0x1Fu);
    h->db = h->cap + (r32(h->cap, 0x14) & ~0x3u);
    uint32_t hcs1 = r32(h->cap, 4), hcs2 = r32(h->cap, 8), hcc1 = r32(h->cap, 0x10);
    h->max_slots = (int)(hcs1 & 0xFF);
    h->max_ports = (int)(hcs1 >> 24);
    h->csz = (hcc1 & 4) ? 64 : 32;

    // bios handoff: ask the firmware to let go (it emulates a ps/2 keyboard through smm until then)
    for (uint32_t off = (hcc1 >> 16) * 4; off; ) {
        uint32_t v = r32(h->cap, off);
        if ((v & 0xFF) == 1) {
            w32(h->cap, off, v | (1u << 24));
            for (uint32_t t0 = pit_ticks; (r32(h->cap, off) & (1u << 16)) && pit_ticks - t0 < PIT_HZ;) {}
            w32(h->cap, off, r32(h->cap, off) & ~(1u << 16));
            w32(h->cap, off + 4, 0xE0000000u);       // smis off, clear their status
        }
        uint32_t next = (v >> 8) & 0xFF;
        off = next ? off + next * 4 : 0;
    }

    w32(h->op, 0, r32(h->op, 0) & ~1u);               // stop
    for (uint32_t t0 = pit_ticks; !(r32(h->op, 4) & 1) && pit_ticks - t0 < PIT_HZ / 5;) {}
    w32(h->op, 0, 2);                                 // reset
    for (uint32_t t0 = pit_ticks; (r32(h->op, 0) & 2) || (r32(h->op, 4) & (1u << 11)); )
        if (pit_ticks - t0 > PIT_HZ) return "reset timed out";
    msleep(10);

    int nscratch = (int)(((hcs2 >> 21) & 0x1F) << 5 | (hcs2 >> 27));
    h->dcbaa = (volatile unsigned long long*)dma_alloc(256 * 8, 64);
    if (!h->dcbaa || !ring_init(&h->cmd, 64)) return "out of dma memory";
    if (nscratch) {
        volatile unsigned long long* sp = (volatile unsigned long long*)dma_alloc((uint32_t)nscratch * 8, 64);
        if (!sp) return "out of dma memory";
        for (int i = 0; i < nscratch; i++) {
            void* page = dma_alloc(4096, 4096);
            if (!page) return "out of dma memory (scratchpad)";
            sp[i] = (uint32_t)page;
        }
        h->dcbaa[0] = (uint32_t)sp;
    }
    h->evt = (volatile uint32_t*)dma_alloc(256 * 16, 64);
    volatile uint32_t* erst = (volatile uint32_t*)dma_alloc(16, 64);
    if (!h->evt || !erst) return "out of dma memory";
    erst[0] = (uint32_t)h->evt; erst[1] = 0; erst[2] = 256; erst[3] = 0;
    h->eidx = 0; h->ecycle = 1;

    w32(h->op, 0x38, (uint32_t)(h->max_slots > 32 ? 32 : h->max_slots));   // config: slots enabled
    if (h->max_slots > 32) h->max_slots = 32;
    w64(h->op, 0x30, (uint32_t)h->dcbaa);
    w64(h->op, 0x18, (uint32_t)h->cmd.trb | 1);       // command ring, cycle 1
    w32(h->rt, 0x28, 1);                              // interrupter 0: one event ring segment
    w64(h->rt, 0x38, (uint32_t)h->evt);
    w64(h->rt, 0x30, (uint32_t)erst);
    w32(h->op, 0, 1);                                 // run (interrupts stay off: we poll)
    for (uint32_t t0 = pit_ticks; r32(h->op, 4) & 1; ) if (pit_ticks - t0 > PIT_HZ / 5) return "would not start";
    hc_count++;
    print("usb: controller "); print_uint((uint32_t)bus); print(":"); print_uint((uint32_t)dev); print("."); print_uint((uint32_t)fn);
    print(", "); print_uint((uint32_t)h->max_ports); print(" ports\n");

    for (int p = 0; p < h->max_ports; p++) {          // power every port
        uint32_t sc = r32(h->op, 0x400 + 0x10 * (uint32_t)p);
        if (!(sc & 0x200)) w32(h->op, 0x400 + 0x10 * (uint32_t)p, (sc & 0x0E00C3E0u) | 0x200);
    }
    msleep(300);                                      // devices take a moment to signal "connected"
    for (int p = 0; p < h->max_ports; p++) {
        uint32_t o = 0x400 + 0x10 * (uint32_t)p;
        uint32_t sc = r32(h->op, o);
        if (!(sc & 1)) continue;                      // nothing plugged in
        if (!(sc & 2)) {                              // usb 2 port: reset it to enable it
            w32(h->op, o, (sc & 0x0E00C3E0u) | 0x10);
            for (uint32_t t0 = pit_ticks; !(r32(h->op, o) & (1u << 21)) && pit_ticks - t0 < PIT_HZ / 2;) {}
            msleep(20);
            sc = r32(h->op, o);
        }
        w32(h->op, o, (sc & 0x0E00C3E0u) | 0x00FE0000u);   // clear every change bit
        if (!(sc & 2)) continue;                      // still not enabled
        attach(h, (int)((sc >> 10) & 0xF), p + 1, 0, 0, 0);
    }
    return 0;
}

void usb_init(void) {
    for (int bus = 0; bus < 256; bus++)
        for (int dev = 0; dev < 32; dev++)
            for (int fn = 0; fn < 8; fn++) {
                uint32_t id = pci_r32(bus, dev, fn, 0);
                if ((id & 0xFFFF) == 0xFFFF) { if (fn == 0) break; continue; }
                if ((pci_r32(bus, dev, fn, 8) >> 8) == 0x0C0330) {   // serial bus / usb / xhci
                    const char* why = hc_init(bus, dev, fn);
                    if (why) { print("usb: controller "); print_uint((uint32_t)bus); print(":"); print_uint((uint32_t)dev);
                               print("."); print_uint((uint32_t)fn); print(" FAILED: "); print(why); print("\n"); }
                }
                if (fn == 0 && !(pci_r32(bus, dev, 0, 0x0C) & 0x800000)) break;
            }
    {
        print("usb: ");
        print_uint((uint32_t)kbd_count); print(kbd_count == 1 ? " keyboard, " : " keyboards, ");
        print_uint((uint32_t)mouse_count); print(mouse_count == 1 ? " mouse\n" : " mice\n");
    }
}

int usb_has_mouse(void) { return mouse_count > 0; }

