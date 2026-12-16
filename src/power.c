// power.c - restart and shut down: acpi as far as that goes (fadt, and the "\_S5_" package of the dsdt), no aml interpreter.
#include "kernel.h"

static uint32_t rd32(const uint8_t* p) { return p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24; }

// the sleep types for "off": _S5_ is Name(_S5_, Package { a, b, ... }) with small numbers. 0 = not there
int s5_find(const uint8_t* t, uint32_t len, int* a, int* b) {
    for (uint32_t i = 36; i + 16 < len; i++) {
        if (memcmp(t + i, "_S5_", 4) || t[i + 4] != 0x12) continue;
        if (t[i - 1] != 0x08 && !(t[i - 1] == '\\' && t[i - 2] == 0x08)) continue;
        const uint8_t* p = t + i + 5;
        p += (p[0] >> 6) + 1;                         // the package's length
        int count = *p++, v[2];
        if (count < 1) continue;
        for (int k = 0; k < 2; k++) {
            if (k >= count) { v[k] = v[0]; break; }
            if (*p == 0x0A) { v[k] = p[1]; p += 2; }  // byte
            else if (*p <= 1) v[k] = *p++;            // zero, one
            else if (*p == 0x0B) { v[k] = p[1]; p += 3; }   // word: the second byte is type b on old machines
            else return 0;
        }
        if (v[0] > 7 || v[1] > 7) return 0;
        *a = v[0]; *b = v[1];
        return 1;
    }
    return 0;
}

#ifndef HOST_TEST
static uint32_t zone[8][2]; static int zones;         // where the firmware said its tables are
void power_zone(uint32_t base, uint32_t len) { if (zones < 8) { zone[zones][0] = base; zone[zones++][1] = len; } }

static int sum_ok(const uint8_t* t, uint32_t len) { uint8_t s = 0; while (len--) s = (uint8_t)(s + *t++); return !s; }
static const uint8_t* table(uint32_t at, const char* sig) {
    const uint8_t* t = (const uint8_t*)at;
    if (at < 0x1000 || at > 0xFFF00000u || memcmp(t, sig, 4)) return 0;
    uint32_t len = rd32(t + 4);
    return len >= 36 && len < 0x400000 && sum_ok(t, len) ? t : 0;
}
static const uint8_t* fadt(void) {
    for (uint32_t at = 0xE0000; at < 0x100000; at += 16) {      // a bios leaves a pointer here
        const uint8_t* r = (const uint8_t*)at;
        if (memcmp(r, "RSD PTR ", 8) || !sum_ok(r, 20)) continue;
        const uint8_t* root = table(rd32(r + 16), "RSDT");
        for (uint32_t i = 36; root && i + 4 <= rd32(root + 4); i += 4) {
            const uint8_t* f = table(rd32(root + i), "FACP");
            if (f) return f;
        }
    }
    for (int z = 0; z < zones; z++)                             // uefi's is not passed on: look through its acpi memory
        for (uint32_t at = (zone[z][0] + 3) & ~3u; at + 116 <= zone[z][0] + zone[z][1]; at += 4) {
            if (*(const uint32_t*)at != 0x50434146u) continue;  // "FACP"
            const uint8_t* f = table(at, "FACP");
            if (f) return f;
        }
    return 0;
}
static void pause(uint32_t ticks) { for (uint32_t t = pit_ticks; pit_ticks - t < ticks; ) __asm__ volatile("hlt"); }
static uint16_t in16(uint16_t port) { uint16_t v; __asm__ volatile("inw %1, %0" : "=a"(v) : "Nd"(port)); return v; }
static void out16(uint16_t port, uint16_t v) { __asm__ volatile("outw %0, %1" : : "a"(v), "Nd"(port)); }

static int saved(const char* args) {
    if (kfs_save(1) || !strcmp(args, "now")) return 1;
    print("the files could not be saved to kittix storage. add \"now\" to do it anyway.\n");
    return 0;
}
void cmd_reboot(const char* args) {
    if (!saved(args)) return;
    print("restarting...\n");
    const uint8_t* f = fadt();
    if (f && rd32(f + 4) >= 129 && rd32(f + 112) & 1u << 10 && f[116] == 1) outb((uint16_t)rd32(f + 120), f[128]);
    pause(PIT_HZ / 2);
    outb(0xCF9, 0x02); outb(0xCF9, 0x06);             // the chipset's reset
    pause(PIT_HZ / 2);
    outb(0x64, 0xFE);                                 // the keyboard controller's
    pause(PIT_HZ / 2);
    struct { uint16_t len; uint32_t at; } __attribute__((packed)) none = { 0, 0 };
    __asm__ volatile("lidt %0; int3" : : "m"(none));  // and a fault without a handler
}
void cmd_shutdown(const char* args) {
    if (!saved(args)) return;
    print("shutting down...\n");
    const uint8_t* f = fadt(), *d = f ? table(rd32(f + 40), "DSDT") : 0;
    int a, b;
    if (d && !(rd32(f + 112) & 1u << 20) && s5_find(d, rd32(d + 4), &a, &b) && rd32(f + 64) && rd32(f + 64) < 0x10000) {
        uint16_t pa = (uint16_t)rd32(f + 64), pb = (uint16_t)rd32(f + 68);
        pause(PIT_HZ);                                // the disks may still be writing what they hold
        if (!(in16(pa) & 1) && rd32(f + 48) && f[52]) {   // acpi is still off
            outb((uint16_t)rd32(f + 48), f[52]);
            for (int i = 0; i < 300 && !(in16(pa) & 1); i++) pause(1);
        }
        out16(pa, (uint16_t)((in16(pa) & ~0x3C00) | a << 10 | 1 << 13));
        if (pb) out16(pb, (uint16_t)((in16(pb) & ~0x3C00) | b << 10 | 1 << 13));
        pause(2 * PIT_HZ);
    }
    print("this pc can't be turned off by kittix. everything is saved: hold its power button.\n");
}
#endif
