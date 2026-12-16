// os.h - what the desktop has instead of the kernel's insides: system calls (src/syscalls.h), wrapped so the rest
// of the desktop can work with files, memory and the network in a plain way. os.c implements it.
#pragma once
#include <stdint.h>
#include <stddef.h>
#include "syscalls.h"

static inline int sys3(int n, int a, int b, int c) {
    int r;
    __asm__ volatile("int $0x80" : "=a"(r) : "a"(n), "b"(a), "c"(b), "d"(c) : "memory");
    return r;
}

// ---- the system
extern struct wm_info os;                   // who is logged in, the clock, memory, disks: as of the last os_refresh()
void os_open(void);                         // first of all
void os_refresh(void);
uint32_t os_ticks(void);
#define pit_ticks os_ticks()                // since the kernel started
#define PIT_HZ 100
int  os_login(const char* name, const char* pw);   // 1 = logged in
void os_speed(int mouse_speed, int accel);
int  os_event(struct wm_event* e, int ms);  // 1 = got one, waits up to ms
long long js_host_now_ms(void);
extern int os_zone;                                   // half hours between the pc's clock and the one shown

// ---- memory. the window manager's extra memory is shared out once, in os_open()
void* kmalloc(size_t n);                    // zeroed. 0 = out of memory
void  kfree(void* p);
extern uint32_t fx_mem;                     // 0, or room for three screens: two snapshots for the effects, and the wallpaper
extern uint32_t photo_mem;                  // 0, or PHOTO_BYTES: the file, the decoded picture, thumbnails
extern uint32_t ram_free_base, ram_free_size;   // the rest: the web browser's
#define FX_BYTES (3u * 1920 * 1080 * 4)
#define PHOTO_BYTES (160u << 20)

// ---- files: a copy of the kernel's tree, without the contents. vfs_lookup() brings it up to date. a node stays the
// same one for as long as the file exists; gen changes when it is deleted
struct FSNode {
    char name[32];
    int is_dir, sys, binary;
    uint32_t len;                           // bytes
    uint32_t mark;                          // file manager: bit n = selected in window n
    uint32_t gen;
    struct FSNode *parent, *first_child, *next_sibling;
    uint32_t id, seen, data_at; char* data; struct FSNode* same;   // os.c's own
};
extern struct FSNode* root_dir;
struct FSNode* vfs_lookup(const char* path);
const char* vfs_data(struct FSNode* f);     // its contents and a 0; valid until the next vfs call. 0 = can't
struct FSNode* vfs_create(struct FSNode* parent, const char* name, int is_dir);
int  vfs_delete(struct FSNode* n);
int  vfs_rename(struct FSNode* n, const char* name);
int  vfs_put(struct FSNode* n, struct FSNode* to, const char* name, int move);   // a copy of n, or n itself, into folder to
int  vfs_can_write(const struct FSNode* n);
int  vfs_can_delete(const struct FSNode* n);
void vfs_touch(const char* path);           // makes an empty file if there is none
int  vfs_write(struct FSNode* f, const void* d, uint32_t len);   // 1 = written

// ---- the kernel's shell, and packages. out: what it printed; progress: told the bytes downloaded so far
void os_shell(const char* line, char* out, int max, void (*progress)(uint32_t got));

// ---- the network: one download at a time, in the background
int  net_fetch_start(char* url, char* buf, int max);        // 0 = one is running. url (1024 bytes) is updated by redirects
int  net_fetch_start_page(char* url, char* buf, int max);   // a page the user opened: the only one that sends and keeps cookies
int  net_fetch_post(char* url, const char* body, char* buf, int max);
void net_fetch_stop(void);
int  net_fetch_poll(int* len, const char** err, uint32_t* got);   // call every round: 1 = still loading. len -1 = failed

// ---- pictures on fat partitions
int  pics_find(struct Pic* out, int max);
int  pic_read(const struct Pic* p, uint8_t* buf, uint32_t max);

// ---- libc-ish
int strcmp(const char* a, const char* b);
int strncmp(const char* a, const char* b, size_t n);
void strcpy(char* to, const char* s);
size_t strlen(const char* s);
void* memcpy(void* dst, const void* src, size_t n);
void* memmove(void* dst, const void* src, size_t n);
void* memset(void* dst, int c, size_t n);
int memcmp(const void* a, const void* b, size_t n);
