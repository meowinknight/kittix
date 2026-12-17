// kernel.h - what kernel.c (files, users, disks, timer, command interpreter) and the drivers share.
#pragma once
#include "io.h"
#include "syscalls.h"

// --- virtual filesystem ---

struct FSNode {
    char name[32];
    int is_dir;
    char* data;                 // the contents, always 0-terminated (an empty file points at a shared "")
    uint32_t cap;               // bytes data can hold (0: the shared "", write through vfs_write / vfs_reserve)
    struct FSNode* parent;
    struct FSNode* first_child;
    struct FSNode* next_sibling;
    uint8_t sys;                // 1 = system directory: cannot be removed, renamed or moved
    uint32_t gen;               // bumped whenever the node is deleted, so a window that still
                                // remembers (pointer, gen) can tell the node it saw is gone
    uint32_t size;              // 0: text (its length is strlen(data)); else a binary file (a program) of this many bytes
};

extern struct FSNode* root_dir;
extern struct FSNode* current_dir;
struct FSNode* find_node(const char* name);
void vfs_touch(const char* name);
void vfs_mkdir(const char* name);
// used by the file manager: they work on any directory, never print, and recycle memory
struct FSNode* vfs_create(struct FSNode* parent, const char* name, int is_dir);  // NULL if the name exists
int vfs_delete(struct FSNode* node);       // node and everything below it; 0 if not allowed
int vfs_can_delete(const struct FSNode* node);
const char* vfs_move_to(struct FSNode* n, struct FSNode* to, const char* leaf);   // into folder `to`, named leaf. 0 = done, else why not
const char* vfs_copy_to(struct FSNode* n, struct FSNode* to, const char* leaf);   // folders with everything in them
int vfs_can_write(const struct FSNode* node);   // may the current user change this directory/file?
struct FSNode* vfs_lookup(const char* path);    // absolute, relative or ~/ path -> node (NULL if missing)
struct FSNode* vfs_mk_child(struct FSNode* parent, const char* name, int is_dir);  // no checks at all
void vfs_clear(void);                           // drops everything below /
struct FSNode* user_home(int idx);              // /root or /home/<name>
const char* vfs_prompt_name(void);              // "~", "/" or the folder name, for prompts

// --- users ---
struct User {
    char name[32];
    char password[32];
    int is_superuser;
    int used;
};
#define MAX_USERS 16
extern struct User users[MAX_USERS];
extern int current_user;
extern int user_count;

// --- ata disks ---
struct AtaDevice {
    int present;
    int bus;            // 0 = primary, 1 = secondary
    int drive;          // 0 = master, 1 = slave
    char model[41];
    uint32_t sectors;   // lba28 sector count (512 bytes/sector)
    char name[16];      // e.g. "ata0-master"
};
#define MAX_ATA_DEVICES 4
extern struct AtaDevice ata_devices[MAX_ATA_DEVICES];
extern int ata_device_count;
int ata_read_sector(int bus, int drive, uint32_t lba, uint8_t* buf512);
int ata_write_sector(int bus, int drive, uint32_t lba, const uint8_t* buf512);
void ata_flush_cache(int bus, int drive);

// --- every disk (disk.c): ata + nvme, and their partitions. all sizes in 4 kb blocks ---
struct Disk {
    char name[16];      // "ata0-master", "nvme0"
    char model[41];
    int nvme;           // 0 = ata (unit = ata_devices index), 1 = nvme
    int unit;
    uint32_t blocks;
};
struct Part {
    char name[24];      // disk name + "p" + partition number, e.g. "nvme0p3"
    int disk;
    uint32_t start, blocks;
    const char* type;   // "basic data", "efi system", ...
    int protect;        // firmware / windows / kittix-install partition: never formatted
};
#define MAX_DISKS 6
#define MAX_PARTS 32
extern struct Disk disks[MAX_DISKS];
extern int disk_count;
extern struct Part parts[MAX_PARTS];
extern int part_count;
void disk_scan(void);                                        // needs the timer running (nvme timeouts)
int  disk_rw(int disk, uint32_t block, void* buf4k, int write);   // 1 = ok
void disk_flush(int disk);
int  vol_find(const char* name, int* disk, uint32_t* start, uint32_t* blocks, int* protect);
void cmd_lsblk(const char* args);

// --- pictures on fat partitions (fat.c) ---
int  pics_find(struct Pic* out, int max);    // .jpg/.jpeg/.png in the top folder and /pictures of every fat partition
int  pic_read(const struct Pic* p, uint8_t* buf, uint32_t max);   // the whole file: its size, or -1
int  fat_find(int part, const char* path, struct Pic* f);   // "efi/limine/kittix.bin" on a fat partition
int  fat_replace(int part, const char* path, const uint8_t* data, uint32_t len, const char** err);

// --- persistent storage (kfs.c) ---
int  kfs_mount(void);              // at boot: 1 = the tree and users came from disk
void power_zone(uint32_t base, uint32_t len);   // power.c
void cmd_reboot(const char* args);
void cmd_shutdown(const char* args);
int  kfs_save(int force);          // 1 = saved, unchanged, or no storage; 0 = failed
int  kfs_on(int disk, uint32_t start);
void cmd_mkkfs(const char* args);
void cmd_sync(const char* args);
#define KITTIX_VERSION "1.1.28"
uint32_t kfs_room(void);                        // kfs.c: bytes the storage can still take (0xFFFFFFFF = no storage)
extern char kfs_warning[128];                   // kfs.c: a storage problem found at boot ("" = none)
int  is_command(const char* name);              // kernel.c: a built-in shell command
void cmd_pkg(const char* args);                 // pkg.c: the package manager
void cmd_update(const char* args);              // pkg.c: refresh, upgrade packages and kittix
int  pkg_rows(struct pkg_row* r, int max);      // installed and available packages, by name
int  sys_newer(const char** version);           // a newer kittix: 0 none known, 1 out, 2 installed and waiting for a restart
void pkg_boot(const char* t, uint32_t len);     // the package the bootloader brought along
struct FSNode* ensure_path(const char* path, int check);   // makes missing folders (check: permissions)

// --- networking (net.c) ---
void cmd_ping(const char* args);
void cmd_remote(const char* args);
int  net_serve(void);                // the remote control server's turn (wmhost.c's loop): 1 = busy
int  remote_event(int* x, int* y, int* b, int* key);   // next tap (key 0) or key from the phone
extern int (*remote_frame)(const uint8_t** out, int full);   // wmhost.c: the changed parts of the screen

// --- memory / time / cpu ---
extern uint32_t heap_size, heap_offset;     // file memory: sized to the pc's ram at boot (heap_offset = bytes in use)
void* kmalloc(size_t size);                 // zeroed; 0 = out of memory
void  kfree(void* p);
void* memmove(void* dst, const void* src, size_t n);
extern uint32_t vfs_version;                // goes up with every change to the files
long long now_ms(void);                     // milliseconds since 1970 (cmos clock once, then the timer)
int  clock_set(const char* t);   // "2026-12-17 14:30"; 0 = not a date
void clock_read(int* hour, int* min, int* day, int* month, int* year);
unsigned long long udiv64(unsigned long long n, unsigned long long d, unsigned long long* r);
int   vfs_reserve(struct FSNode* n, uint32_t len);   // room for len bytes (+ the 0). 0 = out of memory
int   vfs_write(struct FSNode* n, const void* d, uint32_t len);   // replaces the contents. 0 = out of memory
extern volatile uint32_t pit_ticks;
#define PIT_HZ 100
extern uint32_t rm_mem;                     // 0, or RM_BYTES of ram for the phone remote: the last screen sent (rgb565) + one reply
#define RM_BYTES (6u << 20)
void get_uptime_hms(uint32_t* h, uint32_t* m, uint32_t* s);
void cpu_get_brand(char* out);

// --- idt (input.c installs the keyboard + mouse gates) ---
void idt_set_gate(int n, uint32_t handler, uint16_t sel, uint8_t flags);
uint16_t get_cs(void);

// --- text screen + shell ---
extern void (*print_hook)(char);
extern int redir_active;
extern char* g_stdin_data;
void print(const char* str);
void print_char(char c);
void print_uint(uint32_t n);
void read_line(char* buffer);
void clear_screen(void);
void cursor_enable(int on);
void execute_line(char* line);
void usb_init(void);                // xhci: usb keyboards + mice, needs the timer running
void usb_poll(void);
int  usb_has_mouse(void);
extern uint32_t ram_free_base, ram_free_size;   // biggest free ram block (kernel.c, from the boot memory map)
int  http_get(char* url, char* buf, int max, const char** err);
extern void (*http_progress)(uint32_t got);   // net.c: called with the bytes so far while http_get downloads
int  net_fetch_post(char* url, const char* body, char* buf, int max);   // a form post, else like net_fetch_start
int  net_fetch_start(char* url, char* buf, int max);       // http_get in the background; 0 = one is running
int  net_fetch_text(char* url, const char* body, char* buf, int max);   // for a program: no cookies; body: text to post, or 0
void net_fetch_stop(void);                               // drops the running one
int  net_fetch_start_page(char* url, char* buf, int max);   // a page the user opened: the only one that sends and keeps cookies
int  net_fetch_poll(int* len, const char** err, uint32_t* got);   // call every loop: 1 = still loading   // net.c: body length or -1; url follows redirects
void kbd_reset_state(void);        // forget the shell keyboard driver's last scancode

#define HISTORY_SIZE 32
extern char cmd_history[HISTORY_SIZE][256];
extern int history_count;
void history_add(const char* cmd);

extern char kbd_map[128], kbd_map_altgr[128];
extern int kbd_has_altgr;                  // 0: the right alt is an alt like the left one
extern const char keyboard_names[];
int keyboard_set(const char* name);        // 0 = no such layout
const char* keyboard_name(void);
extern char kbd_map_shift[128];
extern int caps_lock;

// --- libc-ish ---
int strcmp(const char* s1, const char* s2);
int strncmp(const char* s1, const char* s2, size_t n);
void strcpy(char* dest, const char* src);
size_t strlen(const char* str);
void* memcpy(void* dst, const void* src, size_t n);
void* memset(void* dst, int c, size_t n);
int memcmp(const void* a, const void* b, size_t n);
void sha256(const void* data, uint32_t len, uint8_t out[32]);

// --- the display (gfx.c) and what runs on it (wmhost.c) ---
void cmd_wm(const char* args);
int  wm_boot(void);                  // the installed desktop, with its login screen. 1 = somebody logged in
int  user_find(const char* name);
int  pw_check(int idx, const char* pw);
void gfx_close(void);              // panic() calls this to get back to the text screen
int  gfx_use_boot_fb(uint32_t magic, uint32_t info);   // uefi: draw the console into the bootloader's framebuffer
void gfx_con_draw(const uint16_t* cells, int row, int col, int cursor_on);
