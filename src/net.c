// net.c - just enough networking to ping: drivers for intel e1000-family and realtek
// rtl8125 ethernet, arp, ipv4, icmp echo, a dhcp client, dns lookups, and one tcp
// connection at a time for http_get() (pkg, and the desktop's browser).
//
// nothing runs in the background: the card is brought up (and dhcp asked for an address)
// the first time `ping` runs, and packets are only looked at while a network command is
// waiting for something. while it waits it also answers arp requests and pings for us.
// the card is polled, never interrupts. no paging, so dma addresses are plain pointers.
#include "kernel.h"
#include "tls.h"

// ---------------------------------------------------------------- e1000
#define RX_N 32
#define TX_N 8
#define BUF_SZ 2048

struct rx_desc { uint32_t addr_lo, addr_hi; uint16_t len, csum; uint8_t status, errors; uint16_t special; };
struct tx_desc { uint32_t addr_lo, addr_hi; uint16_t len; uint8_t cso, cmd, status, css; uint16_t special; };

static volatile uint8_t* nic = (volatile uint8_t*)0;
static struct rx_desc rx_ring[RX_N] __attribute__((aligned(128)));
static struct tx_desc tx_ring[TX_N] __attribute__((aligned(128)));
static uint8_t rx_buf[RX_N][BUF_SZ] __attribute__((aligned(16)));
static uint8_t tx_buf[TX_N][BUF_SZ] __attribute__((aligned(16)));
static int rx_cur, tx_cur;
static uint8_t my_mac[6];

static uint32_t er(uint32_t r) { return *(volatile uint32_t*)(nic + r); }
static void ew(uint32_t r, uint32_t v) { *(volatile uint32_t*)(nic + r) = v; }

// 8254x (qemu's default card, vms), 82574 (qemu e1000e), i217/i218/i219 (laptop onboard ethernet)
static const uint16_t nic_ids[] = {
    0x100E, 0x100F, 0x1004, 0x107C, 0x10D3, 0x153A, 0x153B, 0x155A, 0x1559, 0x15A0, 0x15A1, 0x15A2,
    0x15A3, 0x156F, 0x1570, 0x15B7, 0x15B8, 0x15B9, 0x15BB, 0x15BC, 0x15BD, 0x15BE, 0x15D6, 0x15D7,
    0x15D8, 0x15E3, 0x15DF, 0x15E0, 0x15E1, 0x15E2, 0x0D4E, 0x0D4F, 0x0D4C, 0x0D4D, 0x15FB, 0x15FC,
    0x1A1E, 0x1A1F, 0x0DC5, 0x0DC6, 0x0DC7, 0x0DC8,
};

enum { NIC_E1000 = 1, NIC_RTL8125 = 2 };
static int nic_kind;

// finds a supported card, returns its kind (0 = none)
static int nic_find(int* b, int* d, int* f) {
    for (int bus = 0; bus < 256; bus++)
        for (int dev = 0; dev < 32; dev++)
            for (int fn = 0; fn < 8; fn++) {
                uint32_t id = pci_r32(bus, dev, fn, 0);
                if ((id & 0xFFFF) == 0xFFFF) { if (fn == 0) break; continue; }
                *b = bus; *d = dev; *f = fn;
                if ((id & 0xFFFF) == 0x8086)
                    for (int i = 0; i < (int)(sizeof nic_ids / sizeof nic_ids[0]); i++)
                        if ((id >> 16) == nic_ids[i]) return NIC_E1000;
                if (id == 0x812510EC || id == 0x300010EC) return NIC_RTL8125;   // rtl8125 2.5gbe, killer e3000
                if (fn == 0 && !(pci_r32(bus, dev, 0, 0x0C) & 0x800000)) break;
            }
    return 0;
}

// maps the card's registers: the memory bar at pci config offset `bar`. 0 = ok
static const char* nic_map(int b, int d, int f, int bar) {
    pci_w32(b, d, f, 4, pci_r32(b, d, f, 4) | 0x6);   // memory space + bus master (dma)
    uint32_t lo = pci_r32(b, d, f, bar);
    if ((lo & 0x6) == 0x4 && pci_r32(b, d, f, bar + 4) != 0) return "network card registers are above 4 gb";
    nic = (volatile uint8_t*)(lo & ~0xFu);
    return (const char*)0;
}

// ---------------------------------------------------------------- background task
// a page fetch runs on its own stack. wherever the network code would wait, task_yield() hops back
// to the desktop's main loop, which calls net_fetch_poll() every round to carry on where it left off.
// so the network code stays straight-line and the desktop keeps drawing and taking input meanwhile.
static uint32_t main_esp, task_esp;
static int task_live = 0, in_task = 0;
static uint8_t task_stack[128 * 1024] __attribute__((aligned(16)));   // room for tls's big-number maths
void ctx_switch(uint32_t* save_esp, uint32_t to_esp);   // saves the callee-saved registers, swaps stacks
__asm__(".globl ctx_switch\n"
        "ctx_switch:\n"
        "  push %ebp\n  push %ebx\n  push %esi\n  push %edi\n"
        "  mov 20(%esp), %eax\n  mov 24(%esp), %ecx\n"
        "  mov %esp, (%eax)\n  mov %ecx, %esp\n"
        "  pop %edi\n  pop %esi\n  pop %ebx\n  pop %ebp\n  ret\n");

static void task_yield(void) { if (in_task) ctx_switch(&task_esp, main_esp); }

static int link_wait(int (*up)(void), uint32_t ticks) {
    for (uint32_t t0 = pit_ticks; !up(); ) { if (pit_ticks - t0 > ticks) return 0; task_yield(); }
    return 1;
}

// ---------------------------------------------------------------- realtek rtl8125
// same descriptor format as the older rtl8169 family: { opts1, opts2, addr_lo, addr_hi },
// opts1 = own | end of ring | first | last | length. the card owns a descriptor while bit 31 is set.
struct rtl_desc { volatile uint32_t opts1, opts2, addr_lo, addr_hi; };
static struct rtl_desc rtl_rx[RX_N] __attribute__((aligned(256)));
static struct rtl_desc rtl_tx[TX_N] __attribute__((aligned(256)));
#define RTL_OWN (1u << 31)
#define RTL_EOR (1u << 30)

static uint8_t  r8(uint32_t r) { return *(volatile uint8_t*)(nic + r); }
static void     w8(uint32_t r, uint8_t v) { *(volatile uint8_t*)(nic + r) = v; }
static void     w16(uint32_t r, uint16_t v) { *(volatile uint16_t*)(nic + r) = v; }

// phy registers sit behind the "ocp" window: standard mii register n is at 0xa400 + 2n
static int phy_rw(int reg, int val) {               // val < 0: read
    uint32_t ocp = 0xA400u + (uint32_t)reg * 2;
    ew(0xB8, (val < 0 ? 0 : (1u << 31) | (uint32_t)val) | (ocp << 15));
    for (int i = 0; i < 100000; i++) {
        uint32_t v = er(0xB8);
        if (val < 0 ? (v & (1u << 31)) : !(v & (1u << 31))) return (int)(v & 0xFFFF);
    }
    return -1;
}

static int rtl_link(void) { return (r8(0x6C) & 2) != 0; }   // phystatus.linkstatus

static void rtl_rx_give(int i) {
    rtl_rx[i].opts1 = RTL_OWN | (i == RX_N - 1 ? RTL_EOR : 0) | BUF_SZ;
}

static const char* rtl_init(void) {
    w8(0x37, 0x10);                                   // chipcmd: reset
    for (uint32_t t0 = pit_ticks; (r8(0x37) & 0x10) && pit_ticks - t0 < PIT_HZ;) {}
    ew(0x38, 0);                                      // intrmask (8125): we poll
    ew(0x3C, 0xFFFFFFFFu);                            // clear pending interrupt status
    w8(0x50, 0xC0);                                   // unlock config registers
    w8(0x6F, (uint8_t)(r8(0x6F) | 0xC0));             // pmch: pll on (the firmware may have powered it down)
    ew(0xF0, er(0xF0) & ~(1u << 19));                 // misc: lift the rx gate the uefi driver leaves on at exit

    for (int i = 0; i < 6; i++) my_mac[i] = r8((uint32_t)i);
    if (!(my_mac[0] | my_mac[1] | my_mac[2] | my_mac[3] | my_mac[4] | my_mac[5])) return "network card has no mac address";

    for (int i = 0; i < RX_N; i++) { rtl_rx[i].addr_lo = (uint32_t)rx_buf[i]; rtl_rx[i].addr_hi = 0; rtl_rx[i].opts2 = 0; rtl_rx_give(i); }
    for (int i = 0; i < TX_N; i++) { rtl_tx[i].addr_lo = (uint32_t)tx_buf[i]; rtl_tx[i].addr_hi = 0; rtl_tx[i].opts1 = 0; rtl_tx[i].opts2 = 0; }
    rx_cur = tx_cur = 0;
    ew(0x20, (uint32_t)rtl_tx); ew(0x24, 0);          // tx descriptor ring
    ew(0xE4, (uint32_t)rtl_rx); ew(0xE8, 0);          // rx descriptor ring
    w16(0xDA, BUF_SZ);                                // rx max size: never larger than one buffer
    w8(0x37, 0x0C);                                   // chipcmd: rx + tx on (before the configs, like linux does)
    ew(0x40, (7u << 8) | (3u << 24) | (1u << 7));     // txconfig: dma burst, inter-frame gap, auto fifo
    ew(0x44, (8u << 27) | (7u << 8) | 0x0E);          // rxconfig: fetch, dma burst, accept broadcast/multicast/mine
    ew(0x08, 0xFFFFFFFFu); ew(0x0C, 0xFFFFFFFFu);     // multicast filter: let it through, we sort it out
    w8(0x50, 0x00);                                   // lock config registers

    if (!link_wait(rtl_link, 2 * PIT_HZ)) {           // phy may be powered down: wake it, restart autonegotiation
        phy_rw(0x1F, 0);
        phy_rw(0, 0x1200);
        if (!link_wait(rtl_link, 8 * PIT_HZ)) return "no network link (is the cable plugged in?)";
    }
    return (const char*)0;
}

// ---------------------------------------------------------------- intel e1000
static int e1000_link(void) { return (er(0x0008) & 2) != 0; }   // status.lu

static const char* e1000_init(void) {
    ew(0xD8, 0xFFFFFFFF);                             // imc: mask every interrupt, we poll
    ew(0x0000, er(0x0000) | (1u << 26));              // ctrl.rst
    for (uint32_t t0 = pit_ticks; pit_ticks - t0 < 2;) {}
    for (uint32_t t0 = pit_ticks; (er(0x0000) & (1u << 26)) && pit_ticks - t0 < PIT_HZ;) {}
    ew(0xD8, 0xFFFFFFFF);
    ew(0x0000, (er(0x0000) | (1u << 6) | (1u << 5)) & ~((1u << 3) | (1u << 31)));   // set link up, auto speed

    uint32_t ral = er(0x5400), rah = er(0x5404);      // mac address, loaded from the card's nvm
    for (int i = 0; i < 4; i++) my_mac[i] = (uint8_t)(ral >> (8 * i));
    my_mac[4] = (uint8_t)rah; my_mac[5] = (uint8_t)(rah >> 8);
    if ((ral | (rah & 0xFFFF)) == 0) return "network card has no mac address";
    ew(0x5404, rah | (1u << 31));                     // address valid
    for (int i = 0; i < 128; i++) ew(0x5200 + 4 * i, 0);   // no multicast

    for (int i = 0; i < RX_N; i++) {
        rx_ring[i].addr_lo = (uint32_t)rx_buf[i]; rx_ring[i].addr_hi = 0; rx_ring[i].status = 0;
    }
    ew(0x2800, (uint32_t)rx_ring); ew(0x2804, 0); ew(0x2808, sizeof rx_ring);
    ew(0x2810, 0); ew(0x2818, RX_N - 1);
    rx_cur = 0;
    ew(0x0100, (1u << 1) | (1u << 15) | (1u << 26));  // rctl: enable, accept broadcast, strip crc, 2 kb buffers

    for (int i = 0; i < TX_N; i++) {
        tx_ring[i].addr_lo = (uint32_t)tx_buf[i]; tx_ring[i].addr_hi = 0; tx_ring[i].cmd = 0; tx_ring[i].status = 1;
    }
    ew(0x3800, (uint32_t)tx_ring); ew(0x3804, 0); ew(0x3808, sizeof tx_ring);
    ew(0x3810, 0); ew(0x3818, 0);
    tx_cur = 0;
    ew(0x0410, 0x0060200A);                           // tipg: the datasheet's values
    ew(0x0400, (1u << 1) | (1u << 3) | (0x0Fu << 4) | (0x40u << 12));   // tctl: enable, pad short frames

    if (!link_wait(e1000_link, 5 * PIT_HZ)) return "no network link (is the cable plugged in?)";
    return (const char*)0;
}

// ---------------------------------------------------------------- either card
// 0 = ok, else a reason
static const char* nic_init(void) {
    int b, d, f;
    nic_kind = nic_find(&b, &d, &f);
    if (!nic_kind) return "no supported network card (intel e1000 family or realtek rtl8125; wi-fi is not supported)";
    const char* why = nic_map(b, d, f, nic_kind == NIC_RTL8125 ? 0x18 : 0x10);   // rtl8125: bar 2 is the memory bar
    if (why) return why;
    return nic_kind == NIC_RTL8125 ? rtl_init() : e1000_init();
}

static void nic_send(const void* frame, uint32_t len) {
    if (nic_kind == NIC_RTL8125) {
        struct rtl_desc* t = &rtl_tx[tx_cur];
        for (uint32_t t0 = pit_ticks; (t->opts1 & RTL_OWN) && pit_ticks - t0 < PIT_HZ / 2;) {}   // previous use done
        memcpy(tx_buf[tx_cur], frame, len);
        if (len < 60) { memset(tx_buf[tx_cur] + len, 0, 60 - len); len = 60; }   // pad to the ethernet minimum
        t->opts1 = RTL_OWN | (tx_cur == TX_N - 1 ? RTL_EOR : 0) | (3u << 28) | len;   // first + last fragment
        tx_cur = (tx_cur + 1) % TX_N;
        w8(0x90, 1);                                  // txpoll (8125): normal queue has work
        return;
    }
    struct tx_desc* t = &tx_ring[tx_cur];
    for (uint32_t t0 = pit_ticks; !(t->status & 1) && pit_ticks - t0 < PIT_HZ / 2;) {}   // previous use done
    memcpy(tx_buf[tx_cur], frame, len);
    t->len = (uint16_t)len;
    t->cmd = 0x0B;                                    // end of packet, insert crc, report status
    t->status = 0;
    tx_cur = (tx_cur + 1) % TX_N;
    ew(0x3818, (uint32_t)tx_cur);
}

// ---------------------------------------------------------------- packets
static uint32_t my_ip, net_mask, gw_ip, dns_ip;              // all in network byte order, like on the wire
static int net_ready = 0;

static uint16_t sw16(uint16_t v) { return (uint16_t)((v >> 8) | (v << 8)); }

static uint16_t ip_sum(const void* data, uint32_t len) {
    const uint8_t* p = (const uint8_t*)data;
    uint32_t s = 0;
    for (uint32_t i = 0; i + 1 < len; i += 2) s += (uint32_t)(p[i] << 8 | p[i + 1]);
    if (len & 1) s += (uint32_t)p[len - 1] << 8;
    while (s >> 16) s = (s & 0xFFFF) + (s >> 16);
    return sw16((uint16_t)~s);                        // stored as-is in a little-endian field
}

static uint8_t frame[1514];

// fills an ethernet + ipv4 header in frame[] for `plen` bytes of payload; returns the payload pointer
static uint8_t* ip_header(const uint8_t* dst_mac, uint32_t src, uint32_t dst, uint8_t proto, uint32_t plen) {
    static uint16_t ident = 1;
    memcpy(frame, dst_mac, 6); memcpy(frame + 6, my_mac, 6);
    frame[12] = 0x08; frame[13] = 0x00;
    uint8_t* ip = frame + 14;
    memset(ip, 0, 20);
    ip[0] = 0x45; ip[8] = 64; ip[9] = proto;
    uint16_t tot = sw16((uint16_t)(20 + plen)), id = sw16(ident++);
    memcpy(ip + 2, &tot, 2); memcpy(ip + 4, &id, 2);
    memcpy(ip + 12, &src, 4); memcpy(ip + 16, &dst, 4);
    uint16_t c = ip_sum(ip, 20); memcpy(ip + 10, &c, 2);
    return ip + 20;
}

static void ip_send(uint32_t plen) { nic_send(frame, 14 + 20 + plen); }

// arp cache: a handful of (ip, mac) pairs
static struct { uint32_t ip; uint8_t mac[6]; } arp_tab[8];
static int arp_next;

static void arp_send(uint16_t op, const uint8_t* dst_mac, const uint8_t* tha, uint32_t tpa) {
    static const uint8_t hdr[8] = { 0, 1, 8, 0, 6, 4, 0, 0 };
    memcpy(frame, dst_mac, 6); memcpy(frame + 6, my_mac, 6);
    frame[12] = 0x08; frame[13] = 0x06;
    memcpy(frame + 14, hdr, 8); frame[21] = (uint8_t)op;
    memcpy(frame + 22, my_mac, 6); memcpy(frame + 28, &my_ip, 4);
    memcpy(frame + 32, tha, 6); memcpy(frame + 38, &tpa, 4);
    nic_send(frame, 42);
}

// what the waiting command is looking for
static uint16_t ping_id, ping_seq; static int ping_got; static uint32_t ping_from;
static uint32_t dhcp_xid; static int dhcp_type; static uint32_t dhcp_yiaddr, dhcp_server, dhcp_mask, dhcp_router, dhcp_dns;
static uint16_t dns_id, dns_port; static volatile int dns_done; static uint32_t dns_addr, dns_ttl, dns_from;

// different for every dns query: the cpu's cycle counter, stirred. it makes forged answers hard to guess
// and keeps routers from mixing up queries that would all share one port.
// shortcut: not cryptographic (no rdrand here); fine for ids and ports, not for keys
static uint32_t net_rand(void) {
    static uint32_t x = 0x9E3779B9u;
    uint32_t lo, hi;
    __asm__ volatile("rdtsc" : "=a"(lo), "=d"(hi));
    x ^= lo + (hi << 7); x ^= x << 13; x ^= x >> 17; x ^= x << 5;
    return x;
}

// next name in a dns message (labels or a 2-byte compression pointer): returns the offset after it, -1 = bad
static int dns_skip(const uint8_t* b, int len, int o) {
    while (o < len) {
        if (b[o] == 0) return o + 1;
        if ((b[o] & 0xC0) == 0xC0) return o + 2;
        o += b[o] + 1;
    }
    return -1;
}

static void dns_parse(const uint8_t* b, int len) {
    if (len < 12 || (b[0] << 8 | b[1]) != dns_id || !(b[2] & 0x80)) return;   // not our answer
    dns_done = 1;                                     // answered; dns_addr stays 0 unless an a record follows
    if (b[3] & 0x0F) return;                          // error, e.g. no such name
    int qd = b[4] << 8 | b[5], an = b[6] << 8 | b[7], o = 12;
    for (int i = 0; i < qd && o >= 0; i++) { o = dns_skip(b, len, o); if (o >= 0) o += 4; }
    for (int i = 0; i < an && o >= 0; i++) {
        o = dns_skip(b, len, o);
        if (o < 0 || o + 10 > len) return;
        int type = b[o] << 8 | b[o + 1], cls = b[o + 2] << 8 | b[o + 3], rdlen = b[o + 8] << 8 | b[o + 9];
        o += 10;
        if (o + rdlen > len) return;
        if (type == 1 && cls == 1 && rdlen == 4) {    // a record (cnames come first)
            memcpy(&dns_addr, b + o, 4);
            dns_ttl = (uint32_t)b[o - 6] << 24 | (uint32_t)b[o - 5] << 16 | (uint32_t)b[o - 4] << 8 | b[o - 3];
            return;
        }
        o += rdlen;
    }
}

static void dhcp_parse(const uint8_t* b, uint32_t len) {
    uint32_t xid; memcpy(&xid, b + 4, 4);
    if (len < 240 || b[0] != 2 || xid != dhcp_xid || b[236] != 99 || b[237] != 130) return;
    int type = 0; uint32_t server = 0, mask = 0, router = 0;
    for (uint32_t i = 240; i + 1 < len && b[i] != 255;) {
        if (b[i] == 0) { i++; continue; }
        uint8_t o = b[i], l = b[i + 1];
        if (i + 2 + l > len) break;
        if (o == 53 && l >= 1) type = b[i + 2];
        if (o == 54 && l >= 4) memcpy(&server, b + i + 2, 4);
        if (o == 1 && l >= 4) memcpy(&mask, b + i + 2, 4);
        if (o == 3 && l >= 4) memcpy(&router, b + i + 2, 4);
        if (o == 6 && l >= 4) memcpy(&dhcp_dns, b + i + 2, 4);   // first dns server
        i += 2u + l;
    }
    memcpy(&dhcp_yiaddr, b + 16, 4);
    dhcp_type = type; dhcp_server = server; dhcp_mask = mask; dhcp_router = router;
}

// ---------------------------------------------------------------- tcp (client side, one connection)
// enough for "send a request, read until the server closes": in-order data only (anything else is
// answered with a duplicate ack so the server resends), our own segments are retransmitted by the caller.
static struct {
    uint32_t ip; uint16_t lport, rport; uint8_t mac[6];
    uint32_t snd_nxt, snd_una, rcv_nxt;
    int open;                                         // 0 closed, 1 syn sent, 2 established
    volatile int synack, fin, rst, acked;
    uint8_t* buf; uint32_t max, len;
} tc;
static const uint8_t* route(uint32_t dst, uint32_t* hop);

static void seg_to(const uint8_t* mac, uint32_t ip, uint16_t lport, uint16_t rport, uint32_t snd, uint32_t rcv,
                   uint8_t flags, const void* data, uint32_t n) {
    int syn = flags & 2;
    uint32_t hl = syn ? 24 : 20;                      // a syn carries the mss option
    uint8_t* t = ip_header(mac, my_ip, ip, 6, hl + n);
    uint32_t seq = __builtin_bswap32(snd), ack = __builtin_bswap32(rcv);
    uint16_t sp = sw16(lport), dp = sw16(rport), win = sw16(32768);   // < our 32-frame rx ring
    memcpy(t, &sp, 2); memcpy(t + 2, &dp, 2); memcpy(t + 4, &seq, 4); memcpy(t + 8, &ack, 4);
    t[12] = (uint8_t)((hl / 4) << 4); t[13] = flags;
    memcpy(t + 14, &win, 2); t[16] = t[17] = t[18] = t[19] = 0;
    if (syn) { t[20] = 2; t[21] = 4; t[22] = 0x05; t[23] = 0xB4; }   // mss 1460
    memcpy(t + hl, data, n);
    static uint8_t ps[12 + 1500];                     // checksum covers a pseudo header + the segment
    memcpy(ps, &my_ip, 4); memcpy(ps + 4, &ip, 4);
    ps[8] = 0; ps[9] = 6; ps[10] = (uint8_t)((hl + n) >> 8); ps[11] = (uint8_t)(hl + n);
    memcpy(ps + 12, t, hl + n);
    uint16_t c = ip_sum(ps, 12 + hl + n); memcpy(t + 16, &c, 2);
    ip_send(hl + n);
}
static void tcp_seg(uint8_t flags, const void* data, uint32_t n) { seg_to(tc.mac, tc.ip, tc.lport, tc.rport, tc.snd_nxt, tc.rcv_nxt, flags, data, n); }

static int seq_ge(uint32_t a, uint32_t b) { return (int)(a - b) >= 0; }
static void srv_in(uint32_t src, const uint8_t* mac, uint8_t* t, uint32_t n);

static void tcp_in(uint32_t src, uint8_t* t, uint32_t n) {
    if (!tc.open || n < 20 || src != tc.ip) return;
    uint16_t sp = (uint16_t)(t[0] << 8 | t[1]), dp = (uint16_t)(t[2] << 8 | t[3]);
    if (sp != tc.rport || dp != tc.lport) return;
    uint32_t seq, ack; memcpy(&seq, t + 4, 4); memcpy(&ack, t + 8, 4);
    seq = __builtin_bswap32(seq); ack = __builtin_bswap32(ack);
    uint32_t hl = (uint32_t)(t[12] >> 4) * 4; uint8_t fl = t[13];
    if (hl < 20 || hl > n) return;
    if (fl & 4) { tc.rst = 1; return; }
    if (fl & 16) {                                    // ack: how much of what we sent arrived
        if (seq_ge(ack, tc.snd_una) && seq_ge(tc.snd_nxt, ack)) tc.snd_una = ack;
        if (tc.snd_una == tc.snd_nxt) tc.acked = 1;
    }
    if (tc.open == 1) {
        if ((fl & 18) == 18 && ack == tc.snd_nxt) { tc.rcv_nxt = seq + 1; tc.synack = 1; }
        return;
    }
    uint8_t* d = t + hl; uint32_t dn = n - hl;
    if (seq != tc.rcv_nxt) { if (dn || (fl & 1)) tcp_seg(16, 0, 0); return; }   // out of order: ask again
    if (dn) {
        uint32_t k = tc.len + dn <= tc.max ? dn : tc.max - tc.len;   // page too big: keep the start
        memcpy(tc.buf + tc.len, d, k);
        tc.len += k;
        tc.rcv_nxt += dn;
    }
    if (fl & 1) { tc.rcv_nxt++; tc.fin = 1; }
    if (dn || (fl & 1)) tcp_seg(16, 0, 0);            // ack everything we took
}

static void handle(uint8_t* f, uint32_t len) {
    if (len < 14) return;
    uint16_t type = (uint16_t)(f[12] << 8 | f[13]);
    if (type == 0x0806 && len >= 42 && f[14] == 0 && f[15] == 1 && f[16] == 8 && f[17] == 0) {   // arp, ipv4 over ethernet
        uint32_t spa, tpa; memcpy(&spa, f + 28, 4); memcpy(&tpa, f + 38, 4);
        int i;
        for (i = 0; i < 8 && arp_tab[i].ip != spa; i++) {}
        if (i == 8) { i = arp_next; arp_next = (arp_next + 1) % 8; }
        arp_tab[i].ip = spa; memcpy(arp_tab[i].mac, f + 22, 6);
        if (f[21] == 1 && my_ip && tpa == my_ip) arp_send(2, f + 22, f + 22, spa);
        return;
    }
    if (type != 0x0800 || len < 34) return;
    uint8_t* ip = f + 14;
    uint32_t ihl = (uint32_t)(ip[0] & 0xF) * 4, tot = (uint32_t)(ip[2] << 8 | ip[3]);
    if ((ip[0] >> 4) != 4 || ihl < 20 || tot < ihl || 14 + tot > len) return;
    uint32_t src, dst; memcpy(&src, ip + 12, 4); memcpy(&dst, ip + 16, 4);
    uint8_t* p = ip + ihl; uint32_t plen = tot - ihl;
    if (ip[9] == 17 && plen >= 8 && p[2] == 0 && p[3] == 68) { dhcp_parse(p + 8, plen - 8); return; }   // udp to port 68
    if (ip[9] == 17 && plen >= 8 && p[0] == 0 && p[1] == 53 && (p[2] << 8 | p[3]) == dns_port && src == dns_from) { dns_parse(p + 8, (int)plen - 8); return; }
    if (ip[9] == 6 && my_ip && dst == my_ip && plen >= 4 && p[2] == 0 && p[3] == 80) { srv_in(src, f + 6, p, plen); return; }
    if (ip[9] == 6 && my_ip && dst == my_ip) { tcp_in(src, p, plen); return; }
    if (ip[9] != 1 || plen < 8 || !my_ip || dst != my_ip) return;
    if (p[0] == 0) {                                  // echo reply: is it ours?
        uint16_t id, seq; memcpy(&id, p + 4, 2); memcpy(&seq, p + 6, 2);
        if (id == ping_id && seq == ping_seq) { ping_got = 1; ping_from = src; }
    } else if (p[0] == 8 && plen <= 1400) {           // echo request: answer it
        uint8_t mac[6]; memcpy(mac, f + 6, 6);
        static uint8_t body[1400];
        memcpy(body, p, plen);
        uint8_t* r = ip_header(mac, my_ip, src, 1, plen);
        memcpy(r, body, plen);
        r[0] = 0; r[2] = r[3] = 0;
        uint16_t c = ip_sum(r, plen); memcpy(r + 2, &c, 2);
        ip_send(plen);
    }
}

// handles everything that arrived, until `done` is set or `ticks` pass. 1 = done
// handles the next frame that arrived. 0 = there was none
static uint32_t rx_count;                            // frames that arrived
static int rx_one(void) {
    if (nic_kind == NIC_RTL8125) {
        uint32_t o = rtl_rx[rx_cur].opts1;
        if (o & RTL_OWN) return 0;
        rx_count++;
        if ((o & (3u << 28)) == (3u << 28) && !(o & (1u << 21)) && (o & 0x3FFF) > 4)   // whole frame, no error
            handle(rx_buf[rx_cur], (o & 0x3FFF) - 4);                                  // minus the crc
        rtl_rx_give(rx_cur);
        rx_cur = (rx_cur + 1) % RX_N;
        return 1;
    }
    struct rx_desc* r = &rx_ring[rx_cur];
    if (!(r->status & 1)) return 0;
    rx_count++;
    if ((r->status & 2) && !r->errors) handle(rx_buf[rx_cur], r->len);   // whole frame, no errors
    r->status = 0;
    ew(0x2818, (uint32_t)rx_cur);                 // hand the buffer back to the card
    rx_cur = (rx_cur + 1) % RX_N;
    return 1;
}

static int poll_until(volatile int* done, uint32_t ticks) {
    for (uint32_t t0 = pit_ticks; !*done && pit_ticks - t0 < ticks;)
        if (!rx_one()) task_yield();                  // nothing new: let the desktop run
    return *done;
}

static const uint8_t bcast[6] = { 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF };

// mac of `ip`, asking with arp if needed. 0 = nobody answered
static const uint8_t* arp_lookup(uint32_t ip) {
    for (int tries = 0; tries < 3; tries++) {
        for (int i = 0; i < 8; i++) if (arp_tab[i].ip == ip) return arp_tab[i].mac;
        static const uint8_t zero[6];
        arp_send(1, bcast, zero, ip);
        volatile int never = 0;
        for (uint32_t t0 = pit_ticks; pit_ticks - t0 < PIT_HZ / 2;) {
            poll_until(&never, 1);
            for (int i = 0; i < 8; i++) if (arp_tab[i].ip == ip) return arp_tab[i].mac;
        }
    }
    return (const uint8_t*)0;
}

static void dhcp_send(int type) {
    static uint8_t b[300];
    memset(b, 0, sizeof b);
    b[0] = 1; b[1] = 1; b[2] = 6;
    memcpy(b + 4, &dhcp_xid, 4);
    b[10] = 0x80;                                     // flags: reply by broadcast (we have no address yet)
    memcpy(b + 28, my_mac, 6);
    b[236] = 99; b[237] = 130; b[238] = 83; b[239] = 99;   // magic cookie
    int o = 240;
    b[o++] = 53; b[o++] = 1; b[o++] = (uint8_t)type;
    if (type == 3) {
        b[o++] = 50; b[o++] = 4; memcpy(b + o, &dhcp_yiaddr, 4); o += 4;
        b[o++] = 54; b[o++] = 4; memcpy(b + o, &dhcp_server, 4); o += 4;
    }
    b[o++] = 55; b[o++] = 3; b[o++] = 1; b[o++] = 3; b[o++] = 6;   // ask for subnet mask, router, dns server
    b[o++] = 255;
    uint32_t ulen = 8 + sizeof b;
    uint8_t* u = ip_header(bcast, 0, 0xFFFFFFFFu, 17, ulen);
    u[0] = 0; u[1] = 68; u[2] = 0; u[3] = 67;
    u[4] = (uint8_t)(ulen >> 8); u[5] = (uint8_t)ulen; u[6] = u[7] = 0;   // udp checksum 0 = none
    memcpy(u + 8, b, sizeof b);
    ip_send(ulen);
}

// discover -> offer -> request -> ack. 1 = we have an address
static int dhcp(void) {
    dhcp_xid = 0x4B540000u ^ pit_ticks ^ ((uint32_t)my_mac[5] << 8);
    for (int tries = 0; tries < 3; tries++) {
        volatile int never = 0;
        dhcp_type = 0;
        dhcp_send(1);
        for (uint32_t t0 = pit_ticks; dhcp_type != 2 && pit_ticks - t0 < 2 * PIT_HZ;) poll_until(&never, 1);
        if (dhcp_type != 2) continue;
        dhcp_type = 0;
        dhcp_send(3);
        for (uint32_t t0 = pit_ticks; dhcp_type != 5 && dhcp_type != 6 && pit_ticks - t0 < 2 * PIT_HZ;) poll_until(&never, 1);
        if (dhcp_type != 5) continue;
        my_ip = dhcp_yiaddr;
        net_mask = dhcp_mask ? dhcp_mask : 0x00FFFFFFu;   // 255.255.255.0 if not told
        gw_ip = dhcp_router;
        dns_ip = dhcp_dns ? dhcp_dns : 0x01010101u;   // 1.1.1.1 if the router names none
        return 1;
    }
    return 0;
}

static void print_ip(uint32_t ip) {
    for (int i = 0; i < 4; i++) { print_uint((ip >> (8 * i)) & 0xFF); if (i < 3) print("."); }
}

static int parse_ip(const char* s, uint32_t* out) {
    uint32_t ip = 0;
    for (int i = 0; i < 4; i++) {
        uint32_t v = 0; int digits = 0;
        while (*s >= '0' && *s <= '9' && digits < 4) { v = v * 10 + (uint32_t)(*s++ - '0'); digits++; }
        if (!digits || v > 255) return 0;
        ip |= v << (8 * i);
        if (i < 3 && *s++ != '.') return 0;
    }
    if (*s && *s != ' ') return 0;
    *out = ip;
    return 1;
}

static const char* net_err = "";                     // why the last network call failed

// brings the card up and gets an address, once. 1 = ready. verbose: tell the shell what happens
static int net_up(int verbose) {
    if (net_ready) return 1;
    const char* why = nic_init();
    if (why) { net_err = why; nic = 0; return 0; }
    if (verbose) {
        print("net: link up, mac ");
        for (int i = 0; i < 6; i++) {
            char h[4] = { "0123456789abcdef"[my_mac[i] >> 4], "0123456789abcdef"[my_mac[i] & 15], i < 5 ? ':' : '\n', 0 };
            print(h);
        }
        print("net: asking dhcp for an address...\n");
    }
    if (!dhcp()) { net_err = "no dhcp server answered"; return 0; }
    if (verbose) { print("net: ip "); print_ip(my_ip); print(", router "); print_ip(gw_ip); print("\n"); }
    net_ready = 1;
    return 1;
}

// mac of the next hop towards `dst` (dst itself on our network, else the router). 0 = no answer
static const uint8_t* route(uint32_t dst, uint32_t* hop) {
    *hop = ((dst & net_mask) == (my_ip & net_mask) || !gw_ip) ? dst : gw_ip;
    return arp_lookup(*hop);
}

// name -> address through the dns server dhcp gave us (then 1.1.1.1 and 8.8.8.8 if it stays quiet).
// answers are kept for as long as they say (30 s to 10 min), so a page's images ask only once. 0 = failed
static struct { char name[64]; uint32_t ip, until; } dns_cache[16];
static int dns_silent;                                // 1: nobody answered at all
static uint32_t resolve_once(const char* name) {
    dns_silent = 0;
    int nl = (int)strlen(name);
    for (int i = 0; i < 16; i++)
        if (dns_cache[i].ip && dns_cache[i].until - pit_ticks < 0x80000000u && !strcmp(dns_cache[i].name, name)) return dns_cache[i].ip;
    static uint8_t q[300];
    int n = 12;
    memset(q, 0, 12);
    q[2] = 0x01; q[5] = 1;                            // recursion desired, one question
    for (const char* s = name; *s;) {                 // www.example.com -> 3www7example3com0
        int l = 0;
        while (s[l] && s[l] != '.') l++;
        if (l == 0 || l > 63 || n + l + 6 > (int)sizeof q) { net_err = "bad host name"; return 0; }
        q[n++] = (uint8_t)l; memcpy(q + n, s, (uint32_t)l); n += l;
        s += l; if (*s == '.') s++;
    }
    q[n++] = 0; q[n++] = 0; q[n++] = 1; q[n++] = 0; q[n++] = 1;   // type a, class in
    const uint32_t servers[4] = { dns_ip, dns_ip, 0x01010101u, 0x08080808u };   // ours twice, then public ones
    int routed = 0;
    for (int tries = 0; tries < 4; tries++) {
        uint32_t hop;
        const uint8_t* mac = route(servers[tries], &hop);
        if (!mac) continue;
        routed = 1;
        uint8_t to[6]; memcpy(to, mac, 6);
        uint32_t r = net_rand();
        dns_id = (uint16_t)r; dns_port = (uint16_t)(49152 + (r >> 16) % 16000);
        dns_from = servers[tries]; dns_done = 0; dns_addr = 0; dns_ttl = 0;
        q[0] = (uint8_t)(dns_id >> 8); q[1] = (uint8_t)dns_id;
        uint32_t ulen = 8 + (uint32_t)n;
        uint8_t* u = ip_header(to, my_ip, dns_from, 17, ulen);
        u[0] = (uint8_t)(dns_port >> 8); u[1] = (uint8_t)dns_port; u[2] = 0; u[3] = 53;
        u[4] = (uint8_t)(ulen >> 8); u[5] = (uint8_t)ulen; u[6] = u[7] = 0;   // udp checksum 0 = none
        memcpy(u + 8, q, (uint32_t)n);
        ip_send(ulen);
        if (poll_until(&dns_done, 2 * PIT_HZ)) {
            dns_port = 0;                             // late answers to this query are ignored
            if (!dns_addr) { net_err = "unknown host name"; return 0; }
            if (nl < 64) {
                static int next;
                uint32_t ttl = dns_ttl < 30 ? 30 : dns_ttl > 600 ? 600 : dns_ttl;
                strcpy(dns_cache[next].name, name); dns_cache[next].ip = dns_addr; dns_cache[next].until = pit_ticks + ttl * PIT_HZ;
                next = (next + 1) % 16;
            }
            return dns_addr;
        }
    }
    dns_port = 0;
    net_err = routed ? "the dns server did not answer" : "the router does not answer";
    dns_silent = 1;
    return 0;
}
// silence can also mean that the card stopped, our address ran out or the cable is in another network:
// set everything up again and ask once more
static uint32_t resolve(const char* name) {
    uint32_t ip = resolve_once(name);
    if (ip || !dns_silent) return ip;
    net_ready = 0;
    memset(arp_tab, 0, sizeof arp_tab);
    if (!net_up(0)) return 0;
    uint32_t before = rx_count;
    ip = resolve_once(name);
    if (!ip && dns_silent && rx_count == before) net_err = "the network card receives nothing, even after a restart";
    return ip;
}

void cmd_ping(const char* args) {
    if (task_live) { print("ping: the network is busy (the web browser is loading a page)\n"); return; }
    uint32_t dst = 0;
    char host[128];
    int hn = 0;
    if (!parse_ip(args, &dst)) {                      // not a number: a host name
        while (args[hn] && args[hn] != ' ' && hn < (int)sizeof host - 1) { host[hn] = args[hn]; hn++; }
        if (!hn) { print("usage: ping <ip address or name> [count]   e.g. ping 1.1.1.1, ping google.com\n"); return; }
    }
    host[hn] = 0;
    const char* c = args;
    while (*c && *c != ' ') c++;
    while (*c == ' ') c++;
    uint32_t count = 0;
    while (*c >= '0' && *c <= '9' && count < 1000) count = count * 10 + (uint32_t)(*c++ - '0');
    if (count == 0) count = 4;
    if (!net_up(1) || (hn && !(dst = resolve(host)))) { print("ping: "); print(net_err); print("\n"); return; }

    uint32_t hop;
    const uint8_t* mac = route(dst, &hop);
    if (!mac) {
        print("ping: no answer from "); print_ip(hop); print(hop == dst ? " (not on this network?)\n" : " (the router)\n");
        return;
    }
    uint8_t to[6]; memcpy(to, mac, 6);
    print("PING "); if (hn) { print(host); print(" ("); print_ip(dst); print(")\n"); } else { print_ip(dst); print("\n"); }
    uint32_t got = 0;
    ping_id = sw16(0x4B54);
    for (uint32_t seq = 1; seq <= count; seq++) {
        ping_seq = sw16((uint16_t)seq); ping_got = 0;
        uint8_t* p = ip_header(to, my_ip, dst, 1, 40);
        memset(p, 0, 40);
        p[0] = 8;
        memcpy(p + 4, &ping_id, 2); memcpy(p + 6, &ping_seq, 2);
        for (int i = 8; i < 40; i++) p[i] = (uint8_t)('a' + (i - 8) % 26);
        uint16_t ck = ip_sum(p, 40); memcpy(p + 2, &ck, 2);
        uint32_t t0 = pit_ticks;
        ip_send(40);
        if (poll_until(&ping_got, PIT_HZ)) {
            uint32_t ms = (pit_ticks - t0) * (1000 / PIT_HZ);
            got++;
            print("reply from "); print_ip(ping_from); print(": seq="); print_uint(seq);
            if (ms == 0) print(" time<10 ms\n"); else { print(" time="); print_uint(ms); print(" ms\n"); }
            uint32_t spent = pit_ticks - t0;
            volatile int never = 0;
            if (spent < PIT_HZ) poll_until(&never, PIT_HZ - spent);   // one ping a second; keep answering arp meanwhile
        } else {
            print("no reply: seq="); print_uint(seq); print("\n");
        }
    }
    print_uint(count); print(" sent, "); print_uint(got); print(" received\n");
}

// ---------------------------------------------------------------- http
void* memmove(void* dst, const void* src, size_t n);
static int tcp_connect(uint32_t ip, uint16_t port) {
    uint32_t hop;
    memset(&tc, 0, sizeof tc);
    const uint8_t* mac = route(ip, &hop);
    if (!mac) { memset(dns_cache, 0, sizeof dns_cache); net_err = "the router does not answer"; return 0; }   // the next try asks dns, which repairs
    memcpy(tc.mac, mac, 6);
    tc.ip = ip; tc.rport = port; tc.lport = (uint16_t)(49152 + (pit_ticks * 7919u) % 16000);
    uint32_t isn = pit_ticks * 2654435761u;
    tc.open = 1;
    for (int tries = 0; tries < 3 && !tc.synack && !tc.rst; tries++) {
        tc.snd_nxt = isn; tc.snd_una = isn;
        tcp_seg(2, 0, 0);                             // syn
        tc.snd_nxt = isn + 1;
        poll_until(&tc.synack, 2 * PIT_HZ);
    }
    if (!tc.synack) {
        if (!tc.rst) memset(dns_cache, 0, sizeof dns_cache);   // as above
        tc.open = 0; net_err = tc.rst ? "connection refused" : "the server does not answer";
        return 0;
    }
    tc.snd_una = tc.snd_nxt;
    tc.open = 2;
    tcp_seg(16, 0, 0);                                // ack: connected
    return 1;
}

// sends n bytes (one segment), resending until acknowledged. 1 = ok
static int tcp_write(const void* data, uint32_t n) {
    uint32_t start = tc.snd_nxt;
    for (int tries = 0; tries < 4; tries++) {
        tc.snd_nxt = start; tc.acked = 0;
        tcp_seg(24, data, n);                         // psh + ack
        tc.snd_nxt = start + n;
        if (poll_until(&tc.acked, PIT_HZ) || tc.len || tc.fin) return 1;   // an answer also means it arrived
        if (tc.rst) break;
    }
    net_err = "the server stopped answering";
    return 0;
}

// fetches an http:// url into buf (max bytes). url is updated to where redirects led.
// returns the body length, or -1 with net_err set. https needs tls, which kittix doesn't have.
static const char* http_body;                         // set: the next http_get is a form post with this body

// waits up to 10 s for more than `had` received bytes, then takes in what else is already here. 1 = there is more
static int tcp_more(uint32_t had) {
    for (uint32_t t0 = pit_ticks; tc.len == had && !tc.fin && !tc.rst && pit_ticks - t0 < 10 * PIT_HZ;)
        if (!rx_one()) task_yield();
    for (int i = 0; i < 32 && rx_one(); i++) {}
    return tc.len != had;
}

// the raw tcp byte pipe under tls: received bytes pile up in tc.buf, tls_rpos is how far tls has read
static uint32_t tls_rpos;
static int tls_rd(void* ctx, unsigned char* out, size_t len) {
    (void)ctx;
    if (tls_rpos == tc.len && !tcp_more(tc.len)) return -1;   // closed, or 10 s without a byte
    uint32_t n = tc.len - tls_rpos;
    if (n > len) n = (uint32_t)len;
    memcpy(out, tc.buf + tls_rpos, n);
    tls_rpos += n;
    return (int)n;
}
static int tls_wr(void* ctx, const unsigned char* data, size_t len) {
    (void)ctx;
    if (len > 1200) len = 1200;                       // one tcp segment at a time
    return tcp_write(data, (uint32_t)len) ? (int)len : -1;
}

// cookies: kept in memory only, and only for pages the user opens (not images, styles or scripts), so
// sites can keep a login or a setting but nobody follows along from other sites' pages.
// shortcut: no paths, no dates (an expired cookie is one with max-age <= 0 or a date in 1970), and a site
// under a shared ending like co.uk could set one for all of it; add the public suffix list if that matters.
static struct { char dom[64], nv[600]; uint8_t sub, sec; } jar[48];
static int jar_next, http_page;                       // http_page: the next http_get is such a page
static int low(int c) { return c >= 'A' && c <= 'Z' ? c + 32 : c; }
static int dom_fits(const char* host, const char* dom, int sub) {   // host is dom, or (sub) inside it
    int h = (int)strlen(host), d = (int)strlen(dom);
    if (h == d) return !strcmp(host, dom);
    return sub && h > d && host[h - d - 1] == '.' && !strcmp(host + h - d, dom) && !(host[h - 1] >= '0' && host[h - 1] <= '9');
}
static void cookie_set(const char* v, const char* host, int tls) {   // v: a set-cookie header, up to its \r
    static char nv[600]; char dom[64];
    int n = 0, sub = 0, sec = 0, gone = 0, eq = -1;
    for (; *v && *v != '\r' && *v != '\n' && *v != ';'; v++) {
        if (n == (int)sizeof nv - 1) return;          // too long to keep
        if (*v == '=' && eq < 0) eq = n;
        nv[n++] = *v;
    }
    while (n && nv[n - 1] == ' ') n--;
    nv[n] = 0;
    if (eq < 1 || strlen(host) > 63) return;
    strcpy(dom, host);
    while (*v == ';') {
        char a[12], b[80]; int k = 0, l = 0;
        for (v++; *v == ' '; v++) {}
        for (; *v && *v != '\r' && *v != ';' && *v != '='; v++) if (k < 11) a[k++] = (char)low(*v);
        if (*v == '=') for (v++; *v && *v != '\r' && *v != ';'; v++) if (l < 79) b[l++] = (char)low(*v);
        a[k] = b[l] = 0;
        if (!strcmp(a, "secure")) sec = 1;
        else if (!strcmp(a, "max-age")) gone |= b[0] == '0' || b[0] == '-';
        else if (!strcmp(a, "expires")) { for (int i = 0; i + 4 <= l; i++) gone |= !memcmp(b + i, "1970", 4); }
        else if (!strcmp(a, "domain") && b[0]) {
            const char* d = b + (b[0] == '.'); int dots = 0;
            for (const char* c = d; *c; c++) dots |= *c == '.';
            if (!dots || strlen(d) > 63 || !dom_fits(host, d, 1)) return;   // not this site's to set
            strcpy(dom, d); sub = 1;
        }
    }
    if (sec && !tls) return;
    int at = -1;
    for (int i = 0; i < 48 && at < 0; i++) if (!strcmp(jar[i].dom, dom) && !strncmp(jar[i].nv, nv, (size_t)eq + 1)) at = i;
    if (gone) { if (at >= 0) jar[at].dom[0] = 0; return; }
    for (int i = 0; i < 48 && at < 0; i++) if (!jar[i].dom[0]) at = i;
    if (at < 0) at = jar_next++ % 48;                 // full: the oldest goes
    strcpy(jar[at].dom, dom); strcpy(jar[at].nv, nv); jar[at].sub = (uint8_t)sub; jar[at].sec = (uint8_t)sec;
}

void (*http_progress)(uint32_t got);                 // if set: told the bytes received so far, while a download runs
static int ends_with(const char* s, const char* end) { int a = (int)strlen(s), b = (int)strlen(end); return a >= b && !strcmp(s + a - b, end); }
int http_get(char* url, char* buf, int max, const char** err) {
    const char* body = http_body;
    http_body = 0;
    int page = http_page;
    http_page = 0;
    for (int hops = 0; hops < 6; hops++) {
        *err = "";
        int tls = memcmp(url, "https://", 8) == 0;
        if (!tls && memcmp(url, "http://", 7) != 0) { *err = "only http:// and https:// addresses work"; return -1; }
        char host[128]; int hn = 0;
        const char* u = url + 7 + tls;
        while (*u && *u != '/' && *u != ':' && hn < 127) host[hn++] = (char)low(*u++);
        host[hn] = 0;
        uint32_t port = tls ? 443 : 80;
        if (*u == ':') { port = 0; u++; while (*u >= '0' && *u <= '9') port = port * 10 + (uint32_t)(*u++ - '0'); }
        const char* path = *u ? u : "/";
        if (!hn || !port || port > 65535) { *err = "bad address"; return -1; }

        uint32_t ip;
        if (!net_up(0) || (!parse_ip(host, &ip) && !(ip = resolve(host))) || !tcp_connect(ip, (uint16_t)port)) { *err = net_err; return -1; }
        static char req[16384], cook[8192], safe[3 * net_url_max];
        int cl = 0, sn = 0;
        if (*path != '/') safe[sn++] = '/';           // "http://host?a=b"
        for (const char* c = path; *c && *c != '#' && sn < (int)sizeof safe - 4; c++)
            if ((uint8_t)*c > 32 && (uint8_t)*c < 127) safe[sn++] = *c;
            else { safe[sn++] = '%'; safe[sn++] = "0123456789ABCDEF"[(uint8_t)*c >> 4]; safe[sn++] = "0123456789ABCDEF"[*c & 15]; }
        safe[sn] = 0;
        for (int i = 0; page && i < 48; i++) {
            int l = (int)strlen(jar[i].nv);
            if (!jar[i].dom[0] || (jar[i].sec && !tls) || !dom_fits(host, jar[i].dom, jar[i].sub) || cl + l + 12 > (int)sizeof cook) continue;
            strcpy(cook + cl, cl ? "; " : "Cookie: "); cl += (int)strlen(cook + cl);
            strcpy(cook + cl, jar[i].nv); cl += l;
        }
        if (cl) { cook[cl++] = '\r'; cook[cl++] = '\n'; }
        cook[cl] = 0;
        char clen[12]; int blen = body ? (int)strlen(body) : 0, cn = 0;
        { char t[12]; int tn = 0, v = blen; do { t[tn++] = (char)('0' + v % 10); v /= 10; } while (v); while (tn) clen[cn++] = t[--tn]; clen[cn] = 0; }
        int n = 0;
        const char* parts[] = { body ? "POST " : "GET ", safe, " HTTP/1.0\r\nHost: ", host,
                                "\r\nUser-Agent: Kittix/1.0\r\nAccept: text/html, text/plain, image/jpeg, image/png, */*;q=0.5\r\nAccept-Language: en\r\nConnection: close\r\n", cook,
                                !body ? "" : ends_with(safe, "/git-upload-pack") ? "Content-Type: application/x-git-upload-pack-request\r\nContent-Length: " :   // git's servers insist
                                    "Content-Type: application/x-www-form-urlencoded\r\nContent-Length: ", body ? clen : "",
                                body ? "\r\n" : "", "\r\n", body ? body : "" };
        for (int i = 0; i < 11; i++) for (const char* c = parts[i]; *c && n < (int)sizeof req - 1; c++) req[n++] = *c;
        if (n >= (int)sizeof req - 1) { *err = "form too big to send"; tcp_seg(4, 0, 0); tc.open = 0; return -1; }
        int len;
        if (tls) {                                    // https: encrypted bytes land in the top half of buf,
            int half = max / 2;                       // the decrypted answer in the bottom half
            tc.buf = (uint8_t*)buf + half; tc.max = (uint32_t)(max - half); tc.len = 0; tls_rpos = 0;
            if (!tls_open(host, tls_rd, tls_wr) || !tls_write(req, n)) {
                const char* e = tls_error();
                tcp_seg(4, 0, 0); tc.open = 0;
                *err = e ? e : net_err;
                return -1;
            }
            len = 0;
            for (int got; len < half - 1 && (got = tls_read(buf + len, half - 1 - len)) > 0; ) { len += got; if (http_progress) http_progress((uint32_t)len); }
            tcp_seg(tc.fin ? 17 : 4, 0, 0);
            tc.open = 0;
            if (!tls_ended_ok() || (!len && tls_error())) { *err = tls_error(); return -1; }
        } else {
            tc.buf = (uint8_t*)buf; tc.max = (uint32_t)max - 1; tc.len = 0;
            for (int o = 0; o < n; o += 1200)
                if (!tcp_write(req + o, (uint32_t)(n - o > 1200 ? 1200 : n - o))) { tc.open = 0; *err = net_err; return -1; }
            while (!tc.fin && !tc.rst && tcp_more(tc.len)) if (http_progress) http_progress(tc.len);   // until the server closes
            tcp_seg(tc.fin ? 17 : 4, 0, 0);           // fin + ack, or reset if the server never finished
            tc.open = 0;
            len = (int)tc.len;
        }
        buf[len] = 0;

        int status = 0, hend = -1;
        for (int i = 0; i + 3 < len; i++) if (buf[i] == '\r' && buf[i + 1] == '\n' && buf[i + 2] == '\r' && buf[i + 3] == '\n') { hend = i + 4; break; }
        if (len < 12 || hend < 0 || memcmp(buf, "HTTP/", 5) != 0) { *err = len ? "not an http answer" : "empty answer"; return -1; }
        for (int i = 9; i < 12; i++) status = status * 10 + (buf[i] - '0');
        // headers: location (redirect), transfer-encoding: chunked
        static char loc[net_url_max]; loc[0] = 0; int chunked = 0;
        for (int i = 0; i < hend; i++) {
            if (i && buf[i - 1] != '\n') continue;
            char name[24]; int k = 0;
            while (k < 23 && buf[i + k] && buf[i + k] != ':' && buf[i + k] != '\r') { char c = buf[i + k]; name[k++] = (char)(c >= 'A' && c <= 'Z' ? c + 32 : c); }
            name[k] = 0;
            if (buf[i + k] != ':') continue;
            int v = i + k + 1; while (buf[v] == ' ') v++;
            if (!strcmp(name, "location")) { int j = 0; while (j < net_url_max - 1 && buf[v + j] && buf[v + j] != '\r') { loc[j] = buf[v + j]; j++; } loc[j] = 0; }
            if (page && !strcmp(name, "set-cookie")) cookie_set(buf + v, host, tls);
            if (!strcmp(name, "transfer-encoding") && (buf[v] == 'c' || buf[v] == 'C')) chunked = 1;
        }
        if (status >= 300 && status < 400 && loc[0]) {
            static char next[net_url_max];
            int m = 0, to = 7 + tls;                  // how much of the old address stays
            if (!memcmp(loc, "https://", 8) || !memcmp(loc, "http://", 7)) to = 0;
            else if (loc[0] == '/' && loc[1] == '/') to -= 2;
            else {
                while (url[to] && url[to] != '/' && url[to] != '?') to++;
                if (loc[0] == '?') while (url[to] && url[to] != '?') to++;
                else if (loc[0] != '/') for (int i = to; url[i] && url[i] != '?'; i++) if (url[i] == '/') to = i + 1;
            }
            while (m < to) { next[m] = url[m]; m++; }
            if (to > 8 && loc[0] != '/' && loc[0] != '?' && next[m - 1] != '/' && m < net_url_max - 1) next[m++] = '/';
            for (int i = 0; loc[i] && m < net_url_max - 1; i++) next[m++] = loc[i];
            next[m] = 0;
            strcpy(url, next);
            body = 0;                                     // after a post, a redirect is fetched with get
            continue;
        }
        int bl = len - hend;
        memmove(buf, buf + hend, (uint32_t)bl);
        if (chunked) {                                 // "<hex size>\r\n<data>\r\n" ... "0\r\n\r\n"
            int r = 0, w = 0;
            while (r < bl) {
                int sz = 0, any = 0;
                while (r < bl) { char c = buf[r]; int h = c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 87 : c >= 'A' && c <= 'F' ? c - 55 : -1; if (h < 0) break; sz = sz * 16 + h; r++; any = 1; }
                while (r < bl && buf[r] != '\n') r++;
                r++;
                if (!any || sz == 0) break;
                if (sz > bl - r) sz = bl - r;
                memmove(buf + w, buf + r, (uint32_t)sz); w += sz; r += sz + 2;
            }
            bl = w;
        }
        buf[bl] = 0;
        if (status != 200) *err = "the server answered with an error page";
        return bl;
    }
    *err = "too many redirects";
    return -1;
}

// ---------------------------------------------------------------- background fetch (for the browser)
static struct { char* url; char* buf; int max, len; const char* err; } job;

static void fetch_task(void) {
    job.len = http_get(job.url, job.buf, job.max, &job.err);
    task_live = 0;
    ctx_switch(&task_esp, main_esp);                  // finished: never resumed again
}

// starts fetching url (net_url_max bytes, updated by redirects) into buf. 0 = a fetch is already running
// the same, but posts a form: body is "name=value&..." (must stay valid until the fetch ends)
int net_fetch_post(char* url, const char* body, char* buf, int max) {
    if (task_live) return 0;
    http_body = body;
    return net_fetch_start_page(url, buf, max);
}
int net_fetch_start_page(char* url, char* buf, int max) {
    if (task_live) return 0;
    http_page = 1;
    return net_fetch_start(url, buf, max);
}
int net_fetch_text(char* url, const char* body, char* buf, int max) {   // for programs: no cookies. body: text to post, or 0
    if (task_live) return 0;
    http_body = body;
    return net_fetch_start(url, buf, max);
}
// the task is simply never resumed: what it was working on is set up anew by the next fetch
void net_fetch_stop(void) {
    if (!task_live) return;
    if (tc.open == 2) tcp_seg(4, 0, 0);
    task_live = tc.open = 0; http_body = 0; http_page = 0;
}

int net_fetch_start(char* url, char* buf, int max) {
    if (task_live) return 0;
    job.url = url; job.buf = buf; job.max = max; job.len = -1; job.err = "";
    uint32_t* sp = (uint32_t*)(task_stack + sizeof task_stack);
    *--sp = 0;                                        // fetch_task's own return address (never used)
    *--sp = (uint32_t)fetch_task;                     // where ctx_switch's ret lands
    for (int i = 0; i < 4; i++) *--sp = 0;            // ebp, ebx, esi, edi
    task_esp = (uint32_t)sp;
    task_live = 1;
    return 1;
}

// runs the fetch until it next waits. 1 = still going; 0 = done, *len (-1 = failed) and *err set
int net_fetch_poll(int* len, const char** err, uint32_t* got) {
    if (task_live) {
        in_task = 1;
        ctx_switch(&main_esp, task_esp);
        in_task = 0;
    }
    *got = tc.len;
    if (task_live) return 1;
    *len = job.len; *err = job.err;
    return 0;
}

// ---------------------------------------------------------------- remote control server (port 80)
// `remote` turns it on: a phone on the same network opens http://<our ip>/ and gets a page that
// shows the desktop live and sends taps and keys back. a 6-digit pin guards every request but the
// page itself. the desktop calls net_serve() every loop; nothing runs while it isn't up.
// each request gets its own connection (connection: close), answered from a sliding window.
#define SRV_N 4
#define SRV_WIN (20 * 1460)
#define SRV_MSS 1460
static struct srv {
    int st;                                           // 0 free, 1 syn received, 2 reading the request, 3 sending, 4 fin sent
    uint32_t ip, isn, una, nxt, rcv, last, tick;      // last: when una last moved; tick: last packet from them
    uint16_t rport; uint8_t mac[6];
    char req[768]; int rlen;
    char hdr[200]; int hlen;
    const uint8_t* body; int blen;
} sv[SRV_N];
static int srv_on, srv_bad, srv_frame_conn = -1;
static char srv_pin[8];
int (*remote_frame)(const uint8_t** out, int full);   // set by the desktop while it runs
static struct { short x, y; signed char b; short key; } rq[64];
static int rq_head, rq_tail;

static void rq_push(int x, int y, int b, int key) {
    int n = (rq_tail + 1) % 64;
    if (n == rq_head) return;                         // full: drop it
    rq[rq_tail].x = (short)x; rq[rq_tail].y = (short)y; rq[rq_tail].b = (signed char)b; rq[rq_tail].key = (short)key;
    rq_tail = n;
}
int remote_event(int* x, int* y, int* b, int* key) {
    if (rq_head == rq_tail) return 0;
    *x = rq[rq_head].x; *y = rq[rq_head].y; *b = rq[rq_head].b; *key = rq[rq_head].key;
    rq_head = (rq_head + 1) % 64;
    return 1;
}

static void srv_free(struct srv* c) { if (srv_frame_conn == c - sv) srv_frame_conn = -1; c->st = 0; }
static void srv_seg(struct srv* c, uint8_t flags, uint32_t seq, const void* d, uint32_t n) { seg_to(c->mac, c->ip, 80, c->rport, seq, c->rcv, flags, d, n); }

static const char srv_page[] =
"<!doctype html><html><head><meta name=viewport content='width=device-width,initial-scale=1'><title>kittix remote</title><style>"
"body{margin:0;background:#1e1e1e;color:#eee;font:15px sans-serif}canvas{width:100%;display:block;touch-action:none}"
"#bar{display:flex;flex-wrap:wrap;gap:6px;padding:8px}button,input{background:#333;color:#eee;border:0;border-radius:8px;padding:10px 12px;font-size:16px}"
"#t{flex:1;min-width:120px}#pin{position:fixed;inset:0;display:flex;flex-direction:column;align-items:center;justify-content:center;gap:12px;background:#1e1e1e}"
"#go{background:#3584e4}</style></head><body>"
"<div id=pin><b>kittix remote</b><input id=pv inputmode=numeric placeholder='pin from the remote command'><button id=go>connect</button><div id=msg></div></div>"
"<canvas id=c width=8 height=8></canvas><div id=bar><input id=t placeholder='type here' autocapitalize=off autocomplete=off>"
"<button data-k=27>esc</button><button data-k=9>tab</button><button data-k=10>enter</button><button data-k=8>&#9003;</button>"
"<button data-k=1000>&larr;</button><button data-k=1002>&uarr;</button><button data-k=1003>&darr;</button><button data-k=1001>&rarr;</button></div><script>"
"let K=localStorage.k||'',c=document.getElementById('c'),g=c.getContext('2d'),full=1,W=0,H=0,q=Promise.resolve(),run=0;"
"const $=i=>document.getElementById(i);"
"function send(p,a){q=q.then(()=>fetch(p+'?k='+K+'&'+a).catch(()=>{}))}"
"function key(n){send('/k','c='+n)}"
"function draw(d){let w=d.getUint16(0,1),h=d.getUint16(2,1),T=d.getUint8(4),o=5;if(w!=W||h!=H){W=c.width=w;H=c.height=h}"
"while(o<d.byteLength){let tx=d.getUint16(o,1)*T,ty=d.getUint16(o+2,1)*T;o+=4;let tw=Math.min(T,W-tx),th=Math.min(T,H-ty),im=g.createImageData(tw,th),p=im.data,i=0,n=tw*th;"
"while(i<n){let r=d.getUint8(o)+1,v=d.getUint16(o+1,1);o+=3;let R=v>>11<<3,G=(v>>5&63)<<2,B=(v&31)<<3;R|=R>>5;G|=G>>6;B|=B>>5;"
"for(;r--;i++){let j=i*4;p[j]=R;p[j+1]=G;p[j+2]=B;p[j+3]=255}}g.putImageData(im,tx,ty)}}"
"async function loop(){if(run)return;run=1;for(;;){try{let r=await fetch('/f?k='+K+'&full='+full);"
"if(r.status==403){run=0;show('wrong pin (or too many tries: run remote again)');return}"
"if(r.ok){full=0;draw(new DataView(await r.arrayBuffer()))}}catch(e){}await new Promise(s=>setTimeout(s,60))}}"
"function show(m){$('pin').style.display='flex';$('msg').textContent=m||''}"
"$('go').onclick=()=>{K=$('pv').value.trim();localStorage.k=K;$('pin').style.display='none';full=1;loop()};"
"if(K){$('pin').style.display='none';loop()}"
"function pos(e){let r=c.getBoundingClientRect();return 'x='+Math.round((e.clientX-r.left)*W/r.width)+'&y='+Math.round((e.clientY-r.top)*H/r.height)}"
"let down=0,lm=0;c.onpointerdown=e=>{down=1;c.setPointerCapture(e.pointerId);send('/p',pos(e)+'&b=1')};"
"c.onpointermove=e=>{if(!down)return;let t=Date.now();if(t-lm<40)return;lm=t;send('/p',pos(e)+'&b=1')};"
"c.onpointerup=e=>{down=0;send('/p',pos(e)+'&b=0')};"
"document.querySelectorAll('[data-k]').forEach(b=>b.onclick=()=>key(b.dataset.k));"
"let t=$('t');t.value=' ';t.oninput=e=>{if(e.inputType=='deleteContentBackward')key(8);else if(e.data)for(const ch of e.data)key(ch.charCodeAt(0));t.value=' '};"
"t.onkeydown=e=>{if(e.key=='Enter'){key(10);e.preventDefault()}};"
"const M={Enter:10,Backspace:8,Tab:9,Escape:27,ArrowLeft:1000,ArrowRight:1001,ArrowUp:1002,ArrowDown:1003,Delete:1004,Home:1005,End:1006};"
"document.onkeydown=e=>{if(e.target==t||e.target==$('pv'))return;let n=M[e.key]||(/^F\\d+$/.test(e.key)?2000+ +e.key.slice(1):e.key.length==1?e.key.charCodeAt(0):0);"
"if(n){key(n);e.preventDefault()}};"
"</script></body></html>";

static void sb_str(char* b, int* n, const char* s) { while (*s) b[(*n)++] = *s++; b[*n] = 0; }
static void sb_num(char* b, int* n, uint32_t v) { char t[12]; int k = 0; do { t[k++] = (char)('0' + v % 10); v /= 10; } while (v); while (k) b[(*n)++] = t[--k]; b[*n] = 0; }
static int has_crlf2(const char* s, int n) { for (int i = 0; i + 3 < n; i++) if (s[i] == '\r' && s[i + 1] == '\n' && s[i + 2] == '\r' && s[i + 3] == '\n') return 1; return 0; }
static int qnum(const char* q, const char* name) {   // the number after "name=" in the query, 0 if missing
    int ln = (int)strlen(name);
    for (const char* p = q; *p && *p != ' '; p++)
        if ((p == q || p[-1] == '?' || p[-1] == '&') && !strncmp(p, name, ln) && p[ln] == '=') {
            int v = 0, neg = p[ln + 1] == '-';
            for (p += ln + 1 + neg; *p >= '0' && *p <= '9'; p++) v = v * 10 + (*p - '0');
            return neg ? -v : v;
        }
    return 0;
}
static void srv_reply(struct srv* c, const char* status, const char* type, const void* body, int n) {
    int k = 0; c->hdr[0] = 0;
    sb_str(c->hdr, &k, "HTTP/1.1 "); sb_str(c->hdr, &k, status); sb_str(c->hdr, &k, "\r\nContent-Type: "); sb_str(c->hdr, &k, type);
    sb_str(c->hdr, &k, "\r\nContent-Length: "); sb_num(c->hdr, &k, (uint32_t)n);
    sb_str(c->hdr, &k, "\r\nCache-Control: no-store\r\nConnection: close\r\n\r\n");
    c->hlen = k; c->body = (const uint8_t*)body; c->blen = n; c->st = 3;
}
static void srv_request(struct srv* c) {
    char* r = c->req;
    if (strncmp(r, "GET /", 5)) { srv_reply(c, "405 Method Not Allowed", "text/plain", "", 0); return; }
    char* path = r + 4;
    if (path[1] == ' ' || path[1] == '?') { srv_reply(c, "200 OK", "text/html", srv_page, (int)sizeof srv_page - 1); return; }
    // every other request carries the pin. too many wrong ones and the server stops answering
    const char* kp = path; int ok = 0;
    for (; *kp && *kp != ' '; kp++) if ((kp[-1] == '?' || kp[-1] == '&') && kp[0] == 'k' && kp[1] == '=') { ok = !strncmp(kp + 2, srv_pin, 6) && (kp[8] == '&' || kp[8] == ' '); break; }
    if (!ok || srv_bad >= 20) { if (!ok) srv_bad++; srv_reply(c, "403 Forbidden", "text/plain", "", 0); return; }
    if (path[1] == 'f' && path[2] == '?') {           // the screen: tiles that changed since the last one
        if (srv_frame_conn >= 0 || !remote_frame) { srv_reply(c, "503 Busy", "text/plain", "", 0); return; }
        const uint8_t* out;
        int n = remote_frame(&out, qnum(path, "full"));
        srv_frame_conn = (int)(c - sv);
        srv_reply(c, "200 OK", "application/octet-stream", out, n);
    } else if (path[1] == 'p' && path[2] == '?') {    // pointer: x, y, buttons
        rq_push(qnum(path, "x"), qnum(path, "y"), qnum(path, "b"), 0);
        srv_reply(c, "200 OK", "text/plain", "", 0);
    } else if (path[1] == 'k' && path[2] == '?') {    // a key, as input_key() codes
        int k = qnum(path, "c");
        if (k > 0 && k < 4000) rq_push(0, 0, 0, k);
        srv_reply(c, "200 OK", "text/plain", "", 0);
    } else srv_reply(c, "404 Not Found", "text/plain", "", 0);
}

static void srv_in(uint32_t src, const uint8_t* mac, uint8_t* t, uint32_t n) {
    if (!srv_on || n < 20) return;
    uint16_t sp = (uint16_t)(t[0] << 8 | t[1]);
    uint32_t seq, ack; memcpy(&seq, t + 4, 4); memcpy(&ack, t + 8, 4);
    seq = __builtin_bswap32(seq); ack = __builtin_bswap32(ack);
    uint32_t hl = (uint32_t)(t[12] >> 4) * 4; uint8_t fl = t[13];
    if (hl < 20 || hl > n) return;
    struct srv* c = 0;
    for (int i = 0; i < SRV_N; i++) if (sv[i].st && sv[i].ip == src && sv[i].rport == sp) c = &sv[i];
    if (!c) {
        if ((fl & 0x17) != 2) return;                 // only a fresh syn opens a connection
        for (int i = 0; i < SRV_N && !c; i++) if (!sv[i].st) c = &sv[i];
        if (!c) return;                               // all busy: their syn gets resent
        uint32_t lo, hi; __asm__ volatile("rdtsc" : "=a"(lo), "=d"(hi));
        c->ip = src; c->rport = sp; memcpy(c->mac, mac, 6);
        c->isn = lo ^ (hi << 13); c->una = c->nxt = c->isn + 1; c->rcv = seq + 1;
        c->rlen = 0; c->st = 1; c->last = c->tick = pit_ticks;
    }
    c->tick = pit_ticks;
    if (fl & 4) { srv_free(c); return; }
    if (fl & 2) { if (c->st == 1) srv_seg(c, 0x12, c->isn, 0, 0); return; }   // (re)send syn+ack
    if (fl & 16) {
        if (c->st == 1 && ack == c->isn + 1) c->st = 2;
        if (seq_ge(ack, c->una) && seq_ge(c->nxt, ack) && ack != c->una) { c->una = ack; c->last = pit_ticks; }
    }
    uint8_t* d = t + hl; uint32_t dn = n - hl;
    if (dn || (fl & 1)) {
        if (seq == c->rcv) {
            if (c->st == 2 && dn) {
                int k = (int)dn < (int)sizeof c->req - 1 - c->rlen ? (int)dn : (int)sizeof c->req - 1 - c->rlen;
                memcpy(c->req + c->rlen, d, (uint32_t)k); c->rlen += k; c->req[c->rlen] = 0;
            }
            c->rcv += dn + (fl & 1);
        }
        srv_seg(c, 16, c->nxt, 0, 0);                 // ack (again, if it came out of order)
        if (c->st == 2 && (has_crlf2(c->req, c->rlen) || c->rlen >= (int)sizeof c->req - 1)) srv_request(c);
    }
}

// the desktop calls this every loop. 1 = busy (don't sleep)
int net_serve(void) {
    if (!net_ready) return 0;
    // read what arrived even when nothing waits for it: kittix answers the router's arp checks, so the
    // router keeps knowing where kittix is, and stale broadcasts don't fill the receive ring
    for (int k = 0; k < 64 && rx_one(); k++) {}
    if (!srv_on) return 0;
    int busy = 0;
    static uint8_t seg[SRV_MSS];
    for (int i = 0; i < SRV_N; i++) {
        struct srv* c = &sv[i];
        if (!c->st) continue;
        busy = 1;
        if (pit_ticks - c->tick > 10 * PIT_HZ) { srv_seg(c, 4, c->nxt, 0, 0); srv_free(c); continue; }   // gone quiet: reset
        if (c->st < 3) continue;
        uint32_t base = c->isn + 1, total = (uint32_t)(c->hlen + c->blen), end = base + total;
        if (c->nxt != c->una && pit_ticks - c->last > PIT_HZ / 4) { c->nxt = c->una; c->last = pit_ticks; }   // lost: go back
        if (c->st == 3) {
            while (c->nxt - c->una < SRV_WIN && c->nxt != end) {
                uint32_t off = c->nxt - base, m = total - off < SRV_MSS ? total - off : SRV_MSS;
                for (uint32_t j = 0; j < m; j++) seg[j] = off + j < (uint32_t)c->hlen ? (uint8_t)c->hdr[off + j] : c->body[off + j - c->hlen];
                srv_seg(c, 24, c->nxt, seg, m);
                c->nxt += m;
            }
            if (c->una == end) {                      // everything arrived: close our side
                if (srv_frame_conn == i) srv_frame_conn = -1;
                srv_seg(c, 17, end, 0, 0); c->nxt = end + 1; c->st = 4; c->last = pit_ticks;
            }
        } else {
            if (c->una == end + 1) { srv_free(c); continue; }   // our fin arrived: done
            if (c->nxt == c->una) { srv_seg(c, 17, end, 0, 0); c->nxt = end + 1; }   // resend the fin
        }
    }
    return busy;
}

void cmd_remote(const char* args) {
    if (!strcmp(args, "off")) { srv_on = 0; for (int i = 0; i < SRV_N; i++) sv[i].st = 0; print("remote control: off\n"); return; }
    if (!net_up(1)) { print("remote: "); print(net_err); print("\n"); return; }
    uint32_t lo, hi; __asm__ volatile("rdtsc" : "=a"(lo), "=d"(hi));
    uint32_t r = (lo * 2654435761u) ^ hi ^ (pit_ticks * 40503u);
    for (int i = 0; i < 6; i++) { srv_pin[i] = (char)('0' + r % 10); r /= 10; r ^= lo >> (i * 3); }
    srv_pin[6] = 0;
    srv_bad = 0; srv_on = 1;
    print("remote control: on. on a phone on the same network, open\n    http://"); print_ip(my_ip);
    print("/\nand enter the pin "); print(srv_pin);
    print(". it works while the desktop (wm) runs. `remote off` stops it.\n");
}
