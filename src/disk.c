// disk.c - every disk kittix can read and write, as one list, plus their partitions.
//
// two kinds of disk: ata (old ide, the pio driver in kernel.c, used by qemu and vms) and
// nvme (the m.2 ssd in most laptops, driven here). everything above this file works in
// 4 kb blocks, whatever the disk's own sector size, so partitions must start on a 4 kb
// boundary (every partition tool since ~2010 aligns to 1 mb).
//
// the nvme driver is the smallest thing that works: one controller, namespace 1, one
// admin and one i/o queue, polling instead of interrupts, one 4 kb block per command
// through a bounce buffer. the cpu runs without paging, so dma addresses are just the
// addresses of our static buffers.
#include "kernel.h"

struct Disk disks[MAX_DISKS];
int disk_count = 0;
struct Part parts[MAX_PARTS];
int part_count = 0;

// ---------------------------------------------------------------- nvme
#define NVQ_N 16                                      // entries per queue
static volatile uint8_t* nv = (volatile uint8_t*)0;  // controller registers (bar0)
static uint32_t nv_stride;                            // doorbell spacing in bytes
static uint32_t nv_lba_size;                          // 512 or 4096
static uint8_t nv_asq[4096] __attribute__((aligned(4096)));   // admin submission queue
static uint8_t nv_acq[4096] __attribute__((aligned(4096)));   // admin completion queue
static uint8_t nv_isq[4096] __attribute__((aligned(4096)));   // i/o submission queue
static uint8_t nv_icq[4096] __attribute__((aligned(4096)));   // i/o completion queue
static uint8_t nv_buf[4096] __attribute__((aligned(4096)));   // bounce buffer for every transfer

struct NvQueue { volatile uint32_t* sq; volatile uint32_t* cq; int qid, tail, head, phase; uint16_t cid; };
static struct NvQueue aq, iq;

static uint32_t nr32(uint32_t off) { return *(volatile uint32_t*)(nv + off); }
static void nw32(uint32_t off, uint32_t v) { *(volatile uint32_t*)(nv + off) = v; }

// waits up to `ticks` timer ticks for (reg & mask) == want
static int nv_wait(uint32_t reg, uint32_t mask, uint32_t want, uint32_t ticks) {
    uint32_t t0 = pit_ticks;
    while ((nr32(reg) & mask) != want) {
        if (nr32(0x1C) & 2) return 0;                  // csts.cfs: controller fatal status
        if (pit_ticks - t0 > ticks) return 0;
    }
    return 1;
}

// submits one command and polls for its completion. 1 = success
static int nv_cmd(struct NvQueue* q, uint32_t opcode, uint32_t nsid, void* prp1,
                  uint32_t c10, uint32_t c11, uint32_t c12) {
    volatile uint32_t* e = q->sq + q->tail * 16;
    for (int i = 0; i < 16; i++) e[i] = 0;
    e[0] = opcode | ((uint32_t)q->cid++ << 16);
    e[1] = nsid;
    e[6] = (uint32_t)prp1;
    e[10] = c10; e[11] = c11; e[12] = c12;
    q->tail = (q->tail + 1) % NVQ_N;
    nw32(0x1000 + (uint32_t)(2 * q->qid) * nv_stride, (uint32_t)q->tail);

    volatile uint32_t* c = q->cq + q->head * 4;
    uint32_t t0 = pit_ticks;
    while (((c[3] >> 16) & 1) != (uint32_t)q->phase)
        if (pit_ticks - t0 > 3 * PIT_HZ) return 0;
    uint32_t status = (c[3] >> 17) & 0x7FFF;
    q->head = (q->head + 1) % NVQ_N;
    if (q->head == 0) q->phase ^= 1;
    nw32(0x1000 + (uint32_t)(2 * q->qid + 1) * nv_stride, (uint32_t)q->head);
    return status == 0;
}

// brings up the controller at bus:dev.fn and adds its namespace 1 to disks[]
static void nvme_init(int bus, int dev, int fn) {
    if (nv || disk_count >= MAX_DISKS) return;        // shortcut: first nvme controller only, add a per-controller struct for more
    pci_w32(bus, dev, fn, 4, pci_r32(bus, dev, fn, 4) | 0x6);   // memory space + bus master (dma)
    uint32_t bar0 = pci_r32(bus, dev, fn, 0x10);
    if ((bar0 & 0x6) == 0x4 && pci_r32(bus, dev, fn, 0x14) != 0) return;   // above 4 gb: unreachable without paging
    nv = (volatile uint8_t*)(bar0 & ~0xFu);

    uint32_t cap_lo = nr32(0), cap_hi = nr32(4);
    nv_stride = 4u << (cap_hi & 0xF);
    uint32_t to = ((cap_lo >> 24) & 0xFF) * PIT_HZ / 2 + PIT_HZ;   // cap.to is in 500 ms units
    if (((cap_hi >> 16) & 0xF) != 0) { nv = 0; return; }         // must support 4 kb memory pages

    if (nr32(0x14) & 1) {                                        // running (firmware used it): reset
        nw32(0x14, nr32(0x14) & ~1u);
        if (!nv_wait(0x1C, 1, 0, to)) { nv = 0; return; }
    }
    nw32(0x24, ((NVQ_N - 1) << 16) | (NVQ_N - 1));               // admin queue sizes
    nw32(0x28, (uint32_t)nv_asq); nw32(0x2C, 0);
    nw32(0x30, (uint32_t)nv_acq); nw32(0x34, 0);
    for (int i = 0; i < 4096; i++) { nv_asq[i] = 0; nv_acq[i] = 0; nv_isq[i] = 0; nv_icq[i] = 0; }
    nw32(0x14, (4u << 20) | (6u << 16) | 1);                     // 16-byte cq / 64-byte sq entries, enable
    if (!nv_wait(0x1C, 1, 1, to)) { nv = 0; return; }

    aq.sq = (volatile uint32_t*)nv_asq; aq.cq = (volatile uint32_t*)nv_acq;
    aq.qid = 0; aq.tail = aq.head = 0; aq.phase = 1; aq.cid = 0;

    struct Disk* d = &disks[disk_count];
    if (!nv_cmd(&aq, 0x06, 0, nv_buf, 1, 0, 0)) { nv = 0; return; }   // identify controller
    int n = 0;
    for (int i = 24; i < 64; i++) d->model[n++] = (char)nv_buf[i];
    while (n > 0 && d->model[n - 1] == ' ') n--;
    d->model[n] = '\0';

    if (!nv_cmd(&aq, 0x06, 1, nv_buf, 0, 0, 0)) { nv = 0; return; }   // identify namespace 1
    uint32_t nsze_lo = *(uint32_t*)(nv_buf + 0), nsze_hi = *(uint32_t*)(nv_buf + 4);
    uint32_t lbads = nv_buf[128 + 4 * (nv_buf[26] & 0xF) + 2];
    nv_lba_size = 1u << lbads;
    if (nv_lba_size != 512 && nv_lba_size != 4096) { nv = 0; return; }

    // i/o completion queue 1, then submission queue 1 bound to it (physically contiguous, no interrupts)
    if (!nv_cmd(&aq, 0x05, 0, nv_icq, ((NVQ_N - 1) << 16) | 1, 1, 0)) { nv = 0; return; }
    if (!nv_cmd(&aq, 0x01, 0, nv_isq, ((NVQ_N - 1) << 16) | 1, (1u << 16) | 1, 0)) { nv = 0; return; }
    iq.sq = (volatile uint32_t*)nv_isq; iq.cq = (volatile uint32_t*)nv_icq;
    iq.qid = 1; iq.tail = iq.head = 0; iq.phase = 1; iq.cid = 0;

    // shortcut: block numbers are 32-bit, so only the first 16 tb are used; widen Part/Disk to 64-bit past that
    unsigned long long blocks = (((unsigned long long)nsze_hi << 32) | nsze_lo) / (4096 / nv_lba_size);
    d->blocks = blocks > 0xFFFFFFFFull ? 0xFFFFFFFFu : (uint32_t)blocks;
    strcpy(d->name, "nvme0");
    d->nvme = 1;
    d->unit = 0;
    disk_count++;
}

static int nvme_rw(uint32_t blk, void* buf, int write) {
    uint32_t per = 4096 / nv_lba_size;
    unsigned long long lba = (unsigned long long)blk * per;
    if (write) memcpy(nv_buf, buf, 4096);
    if (!nv_cmd(&iq, write ? 0x01 : 0x02, 1, nv_buf, (uint32_t)lba, (uint32_t)(lba >> 32), per - 1)) return 0;
    if (!write) memcpy(buf, nv_buf, 4096);
    return 1;
}

// ---------------------------------------------------------------- the block interface
int disk_rw(int d, uint32_t blk, void* buf, int write) {
    if (d < 0 || d >= disk_count || blk >= disks[d].blocks) return 0;
    if (disks[d].nvme) return nvme_rw(blk, buf, write);
    struct AtaDevice* a = &ata_devices[disks[d].unit];
    uint8_t* p = (uint8_t*)buf;
    for (uint32_t i = 0; i < 8; i++) {
        int ok = write ? ata_write_sector(a->bus, a->drive, blk * 8 + i, p + i * 512)
                       : ata_read_sector(a->bus, a->drive, blk * 8 + i, p + i * 512);
        if (!ok) return 0;
    }
    return 1;
}

void disk_flush(int d) {
    if (d < 0 || d >= disk_count) return;
    if (disks[d].nvme) nv_cmd(&iq, 0x00, 1, 0, 0, 0, 0);
    else ata_flush_cache(ata_devices[disks[d].unit].bus, ata_devices[disks[d].unit].drive);
}

// ---------------------------------------------------------------- partitions
// gpt type guids as stored on disk (first three fields little-endian)
static const struct { uint8_t guid[16]; const char* name; int protect; } gpt_types[] = {
    { { 0x28,0x73,0x2A,0xC1,0x1F,0xF8,0xD2,0x11,0xBA,0x4B,0x00,0xA0,0xC9,0x3E,0xC9,0x3B }, "efi system", 1 },
    { { 0x16,0xE3,0xC9,0xE3,0x5C,0x0B,0xB8,0x4D,0x81,0x7D,0xF9,0x2D,0xF0,0x02,0x15,0xAE }, "microsoft reserved", 1 },
    { { 0xA4,0xBB,0x94,0xDE,0xD1,0x06,0x40,0x4D,0xA1,0x6A,0xBF,0xD5,0x01,0x79,0xD6,0xAC }, "windows recovery", 1 },
    { { 0xA2,0xA0,0xD0,0xEB,0xE5,0xB9,0x33,0x44,0x87,0xC0,0x68,0xB6,0xB7,0x26,0x99,0xC7 }, "basic data", 0 },
    { { 0xAF,0x3D,0xC6,0x0F,0x83,0x84,0x72,0x47,0x8E,0x79,0x3D,0x69,0xD8,0x47,0x7D,0xE4 }, "linux", 0 },
};

static uint8_t scan_buf[4096];

static void u32_dec(char* out, uint32_t v) {
    char t[12]; int n = 0;
    do { t[n++] = (char)('0' + v % 10); v /= 10; } while (v);
    for (int i = 0; i < n; i++) out[i] = t[n - 1 - i];
    out[n] = '\0';
}

// lba/count are in the disk's own sectors (512 or 4096 bytes)
static void add_part(int d, int index, uint32_t lba, uint32_t count, const char* type, int protect) {
    uint32_t per = disks[d].nvme ? 4096 / nv_lba_size : 8;
    if (part_count >= MAX_PARTS || count == 0 || lba % per) return;   // not 4 kb aligned: not usable here
    struct Part* p = &parts[part_count++];
    strcpy(p->name, disks[d].name);
    char num[12]; u32_dec(num, (uint32_t)index);
    int n = (int)strlen(p->name);
    p->name[n] = 'p';
    strcpy(p->name + n + 1, num);
    p->disk = d;
    p->start = lba / per;
    p->blocks = count / per;
    p->type = type;
    p->protect = protect;
}

static uint32_t rd32(const uint8_t* p) { return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24); }

static void scan_parts(int d) {
    uint32_t ss = disks[d].nvme ? nv_lba_size : 512;
    uint8_t* b = scan_buf;
    if (!disk_rw(d, 0, b, 0) || b[510] != 0x55 || b[511] != 0xAA) return;
    if (b[446 + 4] != 0xEE) {                          // classic mbr: four primary entries
        for (int i = 0; i < 4; i++) {
            const uint8_t* e = b + 446 + 16 * i;
            if (e[4] == 0) continue;
            add_part(d, i + 1, rd32(e + 8), rd32(e + 12), e[4] == 0x7F ? "kittix install" : "mbr", e[4] == 0x7F);
        }
        return;
    }
    // gpt: header in lba 1 (byte ss), entries wherever it says
    if (ss == 4096 && !disk_rw(d, 1, b, 0)) return;
    const uint8_t* h = b + (ss == 512 ? 512 : 0);
    if (memcmp(h, "EFI PART", 8) != 0) return;
    uint32_t elba = rd32(h + 72), n = rd32(h + 80), esz = rd32(h + 84);
    if (esz < 128 || esz > 4096) return;
    if (n > 128) n = 128;
    uint32_t loaded = 0xFFFFFFFFu;
    for (uint32_t i = 0; i < n; i++) {
        unsigned long long off = (unsigned long long)elba * ss + (unsigned long long)i * esz;
        uint32_t blk = (uint32_t)(off / 4096), in = (uint32_t)(off % 4096);
        if (in + esz > 4096) break;
        if (blk != loaded) { if (!disk_rw(d, blk, b, 0)) return; loaded = blk; }
        const uint8_t* e = b + in;
        int empty = 1;
        for (int k = 0; k < 16; k++) if (e[k]) empty = 0;
        if (empty || rd32(e + 36) || rd32(e + 44)) continue;   // unused, or beyond 2^32 sectors
        const char* type = "other"; int protect = 0;
        for (int t = 0; t < (int)(sizeof gpt_types / sizeof gpt_types[0]); t++)
            if (memcmp(e, gpt_types[t].guid, 16) == 0) { type = gpt_types[t].name; protect = gpt_types[t].protect; }
        add_part(d, (int)i + 1, rd32(e + 32), rd32(e + 40) - rd32(e + 32) + 1, type, protect);
    }
}

void disk_scan(void) {
    disk_count = 0;
    part_count = 0;
    for (int i = 0; i < ata_device_count && disk_count < MAX_DISKS; i++) {
        struct Disk* d = &disks[disk_count++];
        strcpy(d->name, ata_devices[i].name);
        strcpy(d->model, ata_devices[i].model);
        d->nvme = 0;
        d->unit = i;
        d->blocks = ata_devices[i].sectors / 8;
    }
    for (int bus = 0; bus < 256; bus++)
        for (int dev = 0; dev < 32; dev++)
            for (int fn = 0; fn < 8; fn++) {
                uint32_t id = pci_r32(bus, dev, fn, 0);
                if ((id & 0xFFFF) == 0xFFFF) { if (fn == 0) break; continue; }
                if ((pci_r32(bus, dev, fn, 8) >> 8) == 0x010802) nvme_init(bus, dev, fn);   // mass storage / nvm / nvme
                if (fn == 0 && !(pci_r32(bus, dev, 0, 0x0C) & 0x800000)) break;            // not multi-function
            }
    for (int d = 0; d < disk_count; d++) scan_parts(d);
}

// a volume is a partition (nvme0p3) or a whole disk (ata0-master). 1 = found
int vol_find(const char* name, int* disk, uint32_t* start, uint32_t* blocks, int* protect) {
    for (int i = 0; i < part_count; i++)
        if (strcmp(parts[i].name, name) == 0) {
            *disk = parts[i].disk; *start = parts[i].start; *blocks = parts[i].blocks; *protect = parts[i].protect;
            return 1;
        }
    for (int i = 0; i < disk_count; i++)
        if (strcmp(disks[i].name, name) == 0) {
            *disk = i; *start = 0; *blocks = disks[i].blocks; *protect = 0;
            return 1;
        }
    return 0;
}

void cmd_lsblk(const char* args) {
    (void)args;
    if (disk_count == 0) { print("lsblk: no disks detected (ide and nvme are supported)\n"); return; }
    char num[12];
    for (int d = 0; d < disk_count; d++) {
        print(disks[d].name); print(": ");
        print(disks[d].model[0] ? disks[d].model : "(unknown model)");
        print(", "); u32_dec(num, disks[d].blocks / 256); print(num);
        print(disks[d].nvme ? " MB (nvme)" : " MB (ide)");
        if (kfs_on(d, 0)) print("  <- kittix storage");
        print("\n");
        for (int i = 0; i < part_count; i++) {
            if (parts[i].disk != d) continue;
            print("  "); print(parts[i].name); print(": ");
            u32_dec(num, parts[i].blocks / 256); print(num); print(" MB, "); print(parts[i].type);
            if (parts[i].protect) print(" (protected)");
            if (kfs_on(d, parts[i].start)) print("  <- kittix storage");
            print("\n");
        }
    }
}
