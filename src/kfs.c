// kfs.c - persistent storage: the whole file tree and the user table, saved to a disk.
//
// the vfs stays in memory exactly as before. a kittix storage volume (a partition, or a
// whole blank disk, set up once with `sudo mkkfs`) holds snapshots of it:
//
//   block 0            superblock: "KITTIXFS", version, slot size
//   slot 0, slot 1     each: a header block (magic, generation, length, crc32), then the payload
//
// a save writes the payload into the older slot, flushes, then writes that slot's header
// and flushes again. a crash at any point leaves the other slot intact, and boot loads the
// newest slot whose crc checks out. nothing tracks "dirty": autosave serialises the tree
// into a crc first (no disk i/o) and only writes when that crc changed.
//
// payload: u32 MAX_USERS, the users[] table, then the tree in pre-order as records
// { u8 depth, u8 is_dir, u8 sys, u8 0, char name[32], u32 len, len bytes of data }
// ended by a depth-0 record. /tmp and /dev are saved empty (they are rebuilt every boot).
#include "kernel.h"

#define KFS_VERSION 1
#define SLOT_MAX_BLOCKS 262144                        // 1 gb per slot (mkkfs uses half the partition, up to this)
#define SLOT_MIN_BLOCKS 64

static int vol_disk = -1;                             // -1 = no storage mounted
char kfs_warning[128];                                // a problem found at boot, for the desktop to show ("" = none)
// the whole story on the console (and from sync); a short line for the desktop's notification
static char warn_long[200];
static void warn(const char* brief, const char* a, const char* b, const char* c) {
    const char* part[4] = { "storage: ", a, b, c };
    int n = 0;
    for (int i = 0; i < 4; i++) for (const char* t = part[i]; *t && n < (int)sizeof warn_long - 1; t++) warn_long[n++] = *t;
    warn_long[n] = 0;
    print(warn_long); print("\n");
    strcpy(kfs_warning, brief);
}
static uint32_t vol_start, slot_blocks;
static char vol_name[24];
static uint32_t cur_gen, cur_len, cur_crc;
static int cur_slot = 1;                              // the slot holding the newest snapshot
static uint8_t blk[4096];

int kfs_on(int disk, uint32_t start) { return vol_disk == disk && vol_start == start; }

// ---------------------------------------------------------------- crc32
static uint32_t crc_table[256];

static uint32_t crc32_update(uint32_t crc, const uint8_t* p, uint32_t n) {
    if (!crc_table[1])
        for (uint32_t i = 0; i < 256; i++) {
            uint32_t c = i;
            for (int k = 0; k < 8; k++) c = (c & 1) ? 0xEDB88320u ^ (c >> 1) : c >> 1;
            crc_table[i] = c;
        }
    while (n--) crc = crc_table[(crc ^ *p++) & 0xFF] ^ (crc >> 8);
    return crc;
}

// ---------------------------------------------------------------- streamed writing
// put() feeds bytes into a crc and, when writing, into 4 kb blocks on disk
static struct { uint8_t buf[4096]; uint32_t fill, len, crc, base, n; int write, ok; } ws;

static void ws_flush(void) {
    if (ws.write && ws.ok) {
        for (uint32_t i = ws.fill; i < 4096; i++) ws.buf[i] = 0;
        ws.ok = ws.n + 1 < slot_blocks && disk_rw(vol_disk, ws.base + 1 + ws.n, ws.buf, 1);
    }
    ws.n++;
    ws.fill = 0;
}

static void put(const void* data, uint32_t n) {
    const uint8_t* p = (const uint8_t*)data;
    ws.crc = crc32_update(ws.crc, p, n);
    ws.len += n;
    while (n) {
        uint32_t k = 4096 - ws.fill < n ? 4096 - ws.fill : n;
        if (ws.write) memcpy(ws.buf + ws.fill, p, k);
        ws.fill += k; p += k; n -= k;
        if (ws.fill == 4096) ws_flush();
    }
}

static void put_tree(struct FSNode* d, int depth) {
    for (struct FSNode* c = d->first_child; c; c = c->next_sibling) {
        uint8_t h[4] = { (uint8_t)depth, (uint8_t)c->is_dir, c->sys, 0 };
        uint32_t len = c->is_dir ? 0 : c->size ? c->size : (uint32_t)strlen(c->data);
        put(h, 4);
        put(c->name, 32);
        put(&len, 4);
        put(c->data, len);
        int volatile_dir = depth == 1 && (strcmp(c->name, "tmp") == 0 || strcmp(c->name, "dev") == 0);
        if (c->is_dir && !volatile_dir && depth < 60) put_tree(c, depth + 1);
    }
}

// one full pass over the snapshot. write = 0 only computes ws.len / ws.crc
static void serialise(int write, uint32_t base) {
    ws.fill = ws.len = ws.n = 0;
    ws.crc = 0xFFFFFFFFu;
    ws.write = write; ws.ok = 1; ws.base = base;
    uint32_t nu = MAX_USERS;
    put(&nu, 4);
    put(users, sizeof users);
    put_tree(root_dir, 1);
    uint8_t end[4] = { 0, 0, 0, 0 };
    put(end, 4);
    if (ws.fill) ws_flush();
    ws.crc ^= 0xFFFFFFFFu;
}

static uint32_t slot_base(int s) { return vol_start + 1 + (uint32_t)s * slot_blocks; }

// saves the tree if it changed since the last save (force: always). 1 = saved or unchanged
int kfs_save(int force) {
    if (vol_disk < 0) return 1;
    serialise(0, 0);
    if (!force && ws.len == cur_len && ws.crc == cur_crc) return 1;
    if (ws.len > (slot_blocks - 1) * 4096) return 0;  // too big for a slot

    int s = cur_slot ^ 1;
    serialise(1, slot_base(s));
    if (!ws.ok) return 0;
    disk_flush(vol_disk);
    memset(blk, 0, sizeof blk);
    uint32_t hdr[4] = { 0x544C534Bu /* "KSLT" */, cur_gen + 1, ws.len, ws.crc };
    memcpy(blk, hdr, sizeof hdr);
    if (!disk_rw(vol_disk, slot_base(s), blk, 1)) return 0;
    disk_flush(vol_disk);
    cur_gen++; cur_slot = s; cur_len = ws.len; cur_crc = ws.crc;
    return 1;
}

// ---------------------------------------------------------------- streamed reading
static struct { uint32_t base, n, pos, left; int ok; } rs;

static void rs_begin(uint32_t base, uint32_t len) { rs.base = base; rs.n = 0; rs.pos = 4096; rs.left = len; rs.ok = 1; }

static int get(void* data, uint32_t n) {
    uint8_t* p = (uint8_t*)data;
    if (!rs.ok || n > rs.left) return rs.ok = 0;
    rs.left -= n;
    while (n) {
        if (rs.pos == 4096) {
            if (!disk_rw(vol_disk, rs.base + 1 + rs.n++, blk, 0)) return rs.ok = 0;
            rs.pos = 0;
        }
        uint32_t k = 4096 - rs.pos < n ? 4096 - rs.pos : n;
        if (p) { memcpy(p, blk + rs.pos, k); p += k; }
        rs.pos += k; n -= k;
    }
    return 1;
}

// reads a slot's whole payload through the crc. 1 = it matches its header
static int slot_check(int s, uint32_t len, uint32_t crc) {
    rs_begin(slot_base(s), len);
    uint32_t c = 0xFFFFFFFFu;
    while (rs.left) {
        uint32_t k = rs.left < 4096 ? rs.left : 4096;
        uint32_t at = rs.pos == 4096 ? 0 : rs.pos;
        if (!get((void*)0, k)) return 0;
        c = crc32_update(c, blk + at, k);             // k never crosses a block: reads start block-aligned
    }
    return (c ^ 0xFFFFFFFFu) == crc;
}

// one record of the tree. 0 = the end (*depth = 0) or a malformed record (rs.ok = 0)
static int rec(uint8_t h[4], char name[32], uint32_t* dlen) {
    if (!get(h, 4)) return 0;
    if (h[0] == 0) return 0;
    if (!get(name, 32) || !get(dlen, 4)) return 0;
    return 1;
}
static int name_ok(char name[32]) {                   // 1..31 chars, no '/', not . or ..
    int n = 0;
    while (n < 32 && name[n]) { if (name[n] == '/') return 0; n++; }
    if (n == 0 || n == 32) return 0;
    return strcmp(name, ".") && strcmp(name, "..");
}

// rebuilds users[] and the tree from a checked slot. the slot is read twice: first only checked
// (a good crc says nothing about the structure), then applied, so a malformed one changes nothing.
// 0 = malformed or doesn't fit in memory, and the live tree and users are untouched
static int slot_apply(int s, uint32_t len) {
    static struct User tmp[MAX_USERS];
    uint8_t h[4];
    char name[32];
    uint32_t dlen, nu;

    rs_begin(slot_base(s), len);
    if (!get(&nu, 4) || nu != MAX_USERS || !get(tmp, sizeof tmp)) return 0;
    int count = 0;
    for (int i = 0; i < MAX_USERS; i++) {
        tmp[i].name[31] = '\0'; tmp[i].password[31] = '\0';
        if (tmp[i].used) count = i + 1;
    }
    if (count == 0) return 0;                         // a system with no users could never be logged into
    int top = 0;
    uint32_t need = 0;                                // memory the tree will take, roughly
    while (rec(h, name, &dlen)) {
        if (h[0] > top + 1 || h[0] >= 63 || h[1] > 1 || h[2] > 1 || !name_ok(name)) return 0;
        if (h[1] && dlen) return 0;                   // a folder has no contents
        if (!get((void*)0, dlen)) return 0;
        top = h[0];
        need += (uint32_t)sizeof(struct FSNode) + 32 + (dlen ? dlen + 1 + 32 : 0);
        if (need > heap_size) return 0;
    }
    if (!rs.ok || rs.left) return 0;                  // cut short, or bytes after the end record

    rs_begin(slot_base(s), len);
    get(&nu, 4); get(tmp, sizeof tmp);
    memcpy(users, tmp, sizeof tmp);
    user_count = count;
    vfs_clear();
    struct FSNode* stack[64];
    stack[0] = root_dir;
    top = 0;
    while (rec(h, name, &dlen)) {
        name[31] = '\0';
        top = h[0];
        struct FSNode* n = vfs_mk_child(stack[top - 1], name, h[1]);
        if (!n || (!h[1] && !vfs_reserve(n, dlen))) { vfs_clear(); return -1; }   // out of memory part way
        n->sys = h[2];
        if (!get(n->is_dir ? (void*)0 : n->data, dlen)) { vfs_clear(); return -1; }
        if (!n->is_dir) {
            n->data[dlen] = '\0';
            n->size = strlen(n->data) < dlen ? dlen : 0;   // a zero byte inside: a binary file
        }
        stack[top] = n;
    }
    return 1;
}

// ---------------------------------------------------------------- mounting
static int is_volume(int d, uint32_t start) {
    if (!disk_rw(d, start, blk, 0) || memcmp(blk, "KITTIXFS", 8) != 0) return 0;
    uint32_t ver, sb;
    memcpy(&ver, blk + 8, 4); memcpy(&sb, blk + 12, 4);
    return ver == KFS_VERSION && sb >= SLOT_MIN_BLOCKS && sb <= SLOT_MAX_BLOCKS;
}

static void mount(int d, uint32_t start, const char* name) {
    vol_disk = d; vol_start = start;
    memcpy(&slot_blocks, blk + 12, 4);                // blk still holds the superblock
    strcpy(vol_name, name);
    cur_gen = cur_len = cur_crc = 0;
    cur_slot = 1;
}

// finds a storage volume and loads its newest good snapshot. 1 = the tree came from disk
int kfs_mount(void) {
    int found = 0;
    for (int i = 0; i < part_count && !found; i++)
        if (is_volume(parts[i].disk, parts[i].start)) { mount(parts[i].disk, parts[i].start, parts[i].name); found = 1; }
    for (int i = 0; i < disk_count && !found; i++)
        if (is_volume(i, 0)) { mount(i, 0, disks[i].name); found = 1; }
    if (!found) {                                     // kittix storage we can't use: say so, never write to it
        for (int i = 0; i < part_count; i++) if (disk_rw(parts[i].disk, parts[i].start, blk, 0) && !memcmp(blk, "KITTIXFS", 8)) { warn("storage: made by another kittix version, not used", parts[i].name, " has kittix storage this version can't read; it is left alone", ""); break; }
        for (int i = 0; i < disk_count && !kfs_warning[0]; i++) if (disk_rw(i, 0, blk, 0) && !memcmp(blk, "KITTIXFS", 8)) warn("storage: made by another kittix version, not used", disks[i].name, " has kittix storage this version can't read; it is left alone", "");
        return 0;
    }

    uint32_t h[2][4];
    for (int s = 0; s < 2; s++) {
        if (!disk_rw(vol_disk, slot_base(s), blk, 0)) memset(blk, 0, 16);
        memcpy(h[s], blk, 16);
        if (h[s][0] != 0x544C534Bu || h[s][2] > (slot_blocks - 1) * 4096) h[s][1] = 0;   // not a valid header
    }
    int order[2] = { h[1][1] > h[0][1] ? 1 : 0, h[1][1] > h[0][1] ? 0 : 1 };
    int bad = 0;                                      // saves that exist but failed their checks
    for (int k = 0; k < 2; k++) {
        int s = order[k];
        if (h[s][1] == 0) continue;
        if (!slot_check(s, h[s][2], h[s][3])) { bad++; continue; }
        int r = slot_apply(s, h[s][2]);
        if (r < 0) {                                  // checked fine but memory ran out: say so, don't save over it
            warn("storage: too little memory to load files, saving is off", "not enough memory to load your files from ", vol_name, "; nothing will be saved this boot");
            vol_disk = -1;
            return 0;
        }
        if (!r) { bad++; continue; }
        cur_gen = h[0][1] > h[1][1] ? h[0][1] : h[1][1];   // the next save must outrank both slots
        cur_slot = s; cur_len = h[s][2]; cur_crc = h[s][3];
        if (bad) warn("storage: newest save was damaged, loaded the older one", "the newest save on ", vol_name, " was damaged; loaded the one before it (changes since then are lost)");
        else { print("storage: loaded your files from "); print(vol_name); print("\n"); }
        return 1;
    }
    if (bad) {                                        // keep the damaged saves: no autosave over them this boot
        warn("storage: every save is damaged, saving is off (see sync)", "every save on ", vol_name, " is damaged, so nothing is saved over them this boot. sudo mkkfs it again to start over");
        vol_disk = -1;
        return 0;
    }
    print("storage: "); print(vol_name); print(" has no saved files yet\n");
    return 0;
}

// bytes the storage can still take, going by the last save (0xFFFFFFFF: no storage, files live in memory only)
uint32_t kfs_room(void) {
    if (vol_disk < 0) return 0xFFFFFFFFu;
    uint32_t cap = (slot_blocks - 1) * 4096;
    return cur_len < cap ? cap - cur_len : 0;
}

// ---------------------------------------------------------------- commands
void cmd_sync(const char* args) {
    (void)args;
    if (vol_disk < 0) {
        if (warn_long[0]) { print(warn_long); print("\n"); return; }
        print("sync: no kittix storage. make one with `sudo mkkfs <partition>` (see lsblk).\n");
        return;
    }
    if (!kfs_save(1)) {
        print("sync: FAILED to save to "); print(vol_name);
        print(ws.len > (slot_blocks - 1) * 4096 ? " (the files no longer fit in it)\n" : " (disk error)\n");
        return;
    }
    print("saved "); print_uint((cur_len + 1023) / 1024); print(" KB to "); print(vol_name); print("\n");
}

// why a volume must not be formatted, or 0. block 0 of it is in blk
static const char* in_use_reason(void) {
    if (blk[510] == 0x55 && blk[511] == 0xAA) return "it has a boot sector or partition table (a formatted file system, or a whole partitioned disk)";
    if (memcmp(blk + 3, "-FVE-FS-", 8) == 0) return "it is bitlocker encrypted";
    if (blk[1080] == 0x53 && blk[1081] == 0xEF) return "it holds an ext2/3/4 file system";
    if (memcmp(blk, "LUKS\xba\xbe", 6) == 0) return "it is luks encrypted";
    uint32_t mb; memcpy(&mb, blk, 4);
    if (mb == 0x1BADB002u) return "it holds a kittix install (installtod)";
    return (const char*)0;
}

void cmd_mkkfs(const char* args) {
    int d, protect;
    uint32_t start, blocks;
    if (args[0] == '\0') {
        print("usage: sudo mkkfs <partition or blank disk>   (run `lsblk` to see names)\n");
        return;
    }
    if (!vol_find(args, &d, &start, &blocks, &protect)) {
        print("mkkfs: no such partition or disk \""); print(args); print("\" (run `lsblk`)\n");
        return;
    }
    if (protect) { print("mkkfs: refusing: that partition belongs to the firmware, windows or a kittix install\n"); return; }
    if (blocks < 1 + 2 * SLOT_MIN_BLOCKS) { print("mkkfs: too small: kittix storage needs at least 1 MB\n"); return; }
    if (!disk_rw(d, start, blk, 0)) { print("mkkfs: cannot read it\n"); return; }
    int reformat = memcmp(blk, "KITTIXFS", 8) == 0;
    const char* why = reformat ? (const char*)0 : in_use_reason();
    if (why) {
        print("mkkfs: refusing: "); print(why); print(".\n");
        print("only use a partition you created for kittix and left unformatted.\n");
        return;
    }

    print("\n!!! mkkfs will ERASE "); print(args); print(" (");
    print_uint(blocks / 256); print(" MB on "); print(disks[d].model[0] ? disks[d].model : disks[d].name); print(")");
    print(reformat ? ", which already holds kittix storage: its saved files will be lost.\n" : ".\n");
    print("anything on it is lost. type the name again to confirm, anything else aborts: ");
    char answer[64];
    read_line(answer);
    if (strcmp(answer, args) != 0) { print("mkkfs: aborted, nothing was written.\n"); return; }

    uint32_t sb = (blocks - 1) / 2;
    if (sb > SLOT_MAX_BLOCKS) sb = SLOT_MAX_BLOCKS;
    memset(blk, 0, sizeof blk);
    int ok = disk_rw(d, start + 1, blk, 1) && disk_rw(d, start + 1 + sb, blk, 1);   // both slots empty
    memcpy(blk, "KITTIXFS", 8);
    uint32_t ver = KFS_VERSION;
    memcpy(blk + 8, &ver, 4); memcpy(blk + 12, &sb, 4);
    ok = ok && disk_rw(d, start, blk, 1);
    disk_flush(d);
    if (!ok) { print("mkkfs: write FAILED; the disk may be read-only or failing.\n"); return; }
    mount(d, start, args);
    if (!kfs_save(1)) { print("mkkfs: storage created, but the first save FAILED.\n"); return; }
    print("mkkfs: done. your files are now saved to "); print(args);
    print(" automatically, after every command\nand every few seconds in the desktop. `sync` saves right away.\n");
}
