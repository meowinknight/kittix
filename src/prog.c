// programs: elf files (usually in /bin) that the shell loads and runs. a program is a separate
// executable built from programs/*.c against programs/kittix.h (or compiled inside kittix by /bin/cc);
// it reaches the kernel only through `int 0x80` system calls.
//
// protection: a program runs in ring 3 (user mode) with paging on. each one has its own 16 mb of
// memory, seen at 64 mb (programs are linked for that address) through its own page directory; the
// kernel image is mapped kernel-only and nothing else at all, so a program that touches the kernel,
// the hardware or another program is stopped with a fault instead of breaking anything. paging is on
// only while program code runs: the kernel turns it off for its own work, system calls included (the
// bios video calls in rm_int10.asm need that, and real hardware does too: see prog_init).
//
// multitasking: up to PROG_MAX programs at once, each with its own kernel stack. the shell or desktop
// (the "main" side) runs them in turn with prog_slice(); a program that computes without stopping is
// taken off the cpu by the timer after its 10 ms slice (only when it's in its own code, ring 3).
#include <stdint.h>
#include "kernel.h"
#include "input.h"
#include "io.h"
#include "prog.h"

#define PROG_BASE 0x04000000u                         // 64 mb: programs/prog.ld links here
#define PROG_SIZE (16u << 20)                         // a program's memory: code, data and stack
#define KSTACK 16384

void ctx_switch(uint32_t* save_esp, uint32_t to_esp);   // net.c: swaps stacks, keeps callee-saved regs
extern char _kernel_bss_end[];                        // linker.ld
#define KERNEL_AT 0x01000000u                         // where the kernel is loaded (16 mb)

enum { key_max = 1024 };                              // keys a program has yet to read: pasted text arrives at once
struct task {
    int state;                                        // 0 free, 1 running, 2 ended (until prog_result)
    int waiting;                                      // ended its turn with nothing to do (prog_wait)
    int gui;                                          // started from the desktop: output through prog_gui
    uint32_t esp;                                     // saved kernel stack pointer while switched out
    int exit_code, crashed;                           // crashed: cpu exception + 1
    uint32_t fault_eip, fault_cs, fault_code;
    int keys[key_max], khead, ktail;
    uint32_t win_bytes;                               // size of its window's picture (0 = no window)
};
static struct task tasks[PROG_MAX];
static uint32_t slot_phys[PROG_MAX];                  // where each task's 16 mb really is (0 = none)
static uint32_t pdir[PROG_MAX][1024] __attribute__((aligned(4096)));
static uint8_t kstack[PROG_MAX][KSTACK] __attribute__((aligned(16)));
static uint32_t main_esp, slice_start;
static volatile int cur = -1;                         // the task on the cpu, -1 = the main side
const struct prog_hooks* prog_gui;
int prog_wm = -1, wm_logged;
uint32_t prog_req[4], prog_wm_mem;
static uint32_t wm_phys;                              // where that memory really is
static int req_ret;
static int fetch_by = -1;                             // the task a download goes into the memory of

// ---- segments: kernel code/data, user code/data, and the tss (it holds the kernel stack the cpu
// switches to when a program is interrupted or makes a system call)
static uint64_t gdt[7];
static uint32_t tss[26];
// a double fault (a fault while starting a fault handler, e.g. on a broken stack) switches to its own
// task, tss_df, with its own stack: it can always say what happened instead of the pc rebooting
static uint32_t tss_df[26];
static uint8_t df_stack[8192] __attribute__((aligned(16)));
static void hex8(uint32_t v) {
    char h[11] = "0x";
    for (int i = 0; i < 8; i++) h[2 + i] = "0123456789abcdef"[v >> (28 - 4 * i) & 15];
    h[10] = 0;
    print(h);
}
static void double_fault(void) {
    __asm__ volatile("mov %%cr0, %%eax\n and $0x7FFFFFFF, %%eax\n mov %%eax, %%cr0" : : : "eax");   // see the screen
    print("\nkernel fault: double fault at ");
    hex8(tss[8]);                                     // the cpu saved the failing code's eip in the main tss
    print(cur >= 0 ? " while a program ran" : " in the kernel");
    print(" - kittix stopped. restart the pc.\n");
    for (;;) __asm__ volatile("cli; hlt");
}
static uint64_t seg(uint32_t base, uint32_t limit, uint32_t access, uint32_t flags) {
    uint32_t lo = (limit & 0xFFFF) | (base & 0xFFFF) << 16;
    uint32_t hi = (base >> 16 & 0xFF) | access << 8 | (limit >> 16 & 0xF) << 16 | flags << 20 | (base & 0xFF000000);
    return (uint64_t)hi << 32 | lo;
}
void gdt_init(void) {
    gdt[1] = seg(0, 0xFFFFF, 0x9A, 0xC);              // 0x08 kernel code
    gdt[2] = seg(0, 0xFFFFF, 0x92, 0xC);              // 0x10 kernel data
    gdt[3] = seg(0, 0xFFFFF, 0xFA, 0xC);              // 0x1b user code
    gdt[4] = seg(0, 0xFFFFF, 0xF2, 0xC);              // 0x23 user data
    tss[2] = 0x10;                                    // ss0
    tss[25] = 104u << 16;                             // no i/o permission map: ring 3 gets no ports
    gdt[5] = seg((uint32_t)tss, 103, 0x89, 0);        // 0x28 tss
    tss_df[7] = (uint32_t)pdir[0];                    // cr3: maps the kernel 1:1, like every directory
    tss_df[8] = (uint32_t)double_fault;               // eip
    tss_df[9] = 2;                                    // eflags: interrupts off
    tss_df[14] = (uint32_t)&df_stack[sizeof df_stack];   // esp
    tss_df[18] = tss_df[20] = tss_df[21] = tss_df[22] = tss_df[23] = 0x10;   // es, ss, ds, fs, gs
    tss_df[19] = 0x08;                                // cs
    tss_df[25] = 104u << 16;
    gdt[6] = seg((uint32_t)tss_df, 103, 0x89, 0);     // 0x30 double fault tss
    __asm__ volatile("pushf\n andl $~0x44000, (%%esp)\n popf" : : : "memory");   // nt, ac: whatever the bootloader left
    struct __attribute__((packed)) { uint16_t lim; uint32_t base; } d = { sizeof gdt - 1, (uint32_t)gdt };
    __asm__ volatile("lgdt %0\n"
                     "mov $0x10, %%ax\n mov %%ax, %%ds\n mov %%ax, %%es\n mov %%ax, %%fs\n mov %%ax, %%gs\n mov %%ax, %%ss\n"
                     "ljmp $0x08, $1f\n1:\n"
                     "mov $0x28, %%ax\n ltr %%ax\n" : : "m"(d) : "eax", "memory");
}

static void paging(int t) {                           // t >= 0: on, with task t's memory; -1: off
    if (t >= 0) __asm__ volatile("mov %0, %%cr3\n mov %%cr0, %%eax\n or $0x80000000, %%eax\n mov %%eax, %%cr0" : : "r"(pdir[t]) : "eax", "memory");
    else __asm__ volatile("mov %%cr0, %%eax\n and $0x7FFFFFFF, %%eax\n mov %%eax, %%cr0" : : : "eax", "memory");
}

// a program address -> where it is in memory, for the kernel while paging is off
static uint8_t* P(int t, uint32_t va) { return (uint8_t*)(va >= WM_MEM_AT ? wm_phys + (va - WM_MEM_AT) : slot_phys[t] + (va - PROG_BASE)); }
static char* U(uint32_t va) { return (char*)P(cur, va); }   // a system call argument, unpaged
static int ok_range(uint32_t p, uint32_t n) {
    if (p >= WM_MEM_AT) return cur == prog_wm && n <= prog_wm_mem && p - WM_MEM_AT <= prog_wm_mem - n;
    return p >= PROG_BASE && n <= PROG_SIZE && p - PROG_BASE <= PROG_SIZE - n;
}
uint32_t prog_phys(int t, uint32_t va) { return (uint32_t)P(t, va); }
static int ok_str(uint32_t p) {                       // a 0-terminated string inside the running program's memory
    for (uint32_t i = 0; ok_range(p + i, 1); i++) if (!*(const char*)P(cur, p + i)) return 1;
    return 0;
}

// between turns (cur = -1) these look at the window manager's memory: the main side is doing its prog_req
void* prog_mem(uint32_t va, uint32_t n) {
    int was = cur;
    if (cur < 0) cur = prog_wm;
    void* p = cur >= 0 && ok_range(va, n) ? P(cur, va) : 0;
    cur = was;
    return p;
}
char* prog_str(uint32_t va) {
    int was = cur;
    if (cur < 0) cur = prog_wm;
    char* p = cur >= 0 && ok_str(va) ? U(va) : 0;
    cur = was;
    return p;
}

void prog_wm_start(int t) {
    uint32_t at = (ram_free_base + (4u << 20) - 1) & ~((4u << 20) - 1);   // whole 4 mb pages of plain free ram (see prog_init)
    uint32_t end = (ram_free_base + ram_free_size) & ~((4u << 20) - 1);
    wm_phys = at;
    prog_wm_mem = end > at ? end - at : 0;
    if (prog_wm_mem > 0xC0000000u) prog_wm_mem = 0xC0000000u;
    memset((void*)at, 0, prog_wm_mem);                // whatever the last session left there
    for (uint32_t i = 0; i < prog_wm_mem >> 22; i++) pdir[t][(WM_MEM_AT >> 22) + i] = (at + (i << 22)) | 0x87;
    prog_req[0] = 0;
    prog_wm = t;
}
void prog_wm_answer(int ret) { req_ret = ret; prog_req[0] = 0; }
// ---- switching: every switch goes between a task and the main side
static void to_main(void) {                           // from inside a system call
    ctx_switch(&tasks[cur].esp, main_esp);
    paging(-1);                                       // prog_slice switched it on to come back here
    __asm__ volatile("sti");
}

// the calls that may take long or need the big stack: the main side does them (wmcalls.c), the window manager waits
static int wm_ask(uint32_t n, uint32_t a, uint32_t b, uint32_t c) {
    prog_req[1] = a; prog_req[2] = b; prog_req[3] = c; prog_req[0] = n;
    while (prog_req[0]) to_main();
    return req_ret;
}

void prog_wait(void) { tasks[cur].waiting = 1; to_main(); }
int  prog_waiting(int t) { return tasks[t].waiting; }

// the timer interrupt calls this with the interrupted code's cs (boot.s): a program in its own code
// (ring 3) that has had its slice goes back to the main side. never inside a system call.
void prog_preempt(uint32_t cs) {
    if (cur >= 0 && (cs & 3) == 3 && pit_ticks != slice_start) ctx_switch(&tasks[cur].esp, main_esp);
}

static void finish(int code, int crash) {
    tasks[cur].exit_code = code;
    tasks[cur].crashed = crash;
    tasks[cur].state = 2;
    ctx_switch(&tasks[cur].esp, main_esp);            // never comes back
}

// ---- system calls: eax = number, ebx / ecx / edx = arguments, result in eax
static int sys_fetch(const struct fetch* f) {
    static char url[net_url_max], post[1024];
    uint32_t u = (uint32_t)f->url, p = (uint32_t)f->post, b = (uint32_t)f->buf, e = (uint32_t)f->err;
    int len = -1; uint32_t got; const char* err = "the network is busy";
    if (!ok_str(u) || (p && !ok_str(p)) || f->max < 1024 || !ok_range(b, (uint32_t)f->max) || !ok_range(e, 128)) return -1;
    if (strlen(U(u)) >= sizeof url || (p && strlen(U(p)) >= sizeof post)) return -1;
    if (fetch_by < 0) {
        strcpy(url, U(u));
        if (p) strcpy(post, U(p));
        // not net_fetch_post: that one sends and keeps the browser's cookies
        if (net_fetch_text(url, p ? post : 0, U(b), f->max)) {
            fetch_by = cur;
            while (net_fetch_poll(&len, &err, &got)) to_main();   // prog_kill stops it
            fetch_by = -1;
        }
    }
    int i = 0;
    for (; err && err[i] && i < 127; i++) U(e)[i] = err[i];
    U(e)[i] = 0;
    return len;
}
struct regs { uint32_t edi, esi, ebp, esp, ebx, edx, ecx, eax, es, ds; };   // as the stub pushed them

static int key_get(struct task* k) {
    if (k->khead == k->ktail) return -1;
    int c = k->keys[k->ktail];
    k->ktail = (k->ktail + 1) % key_max;
    return c;
}

void prog_syscall(struct regs* r) {
    paging(-1);                                       // the kernel's own work runs unpaged; U() finds program memory
    // self-check: a program always runs with the user data segment. anything else means a switch
    // back into it lost its segments (a kernel bug that resets real pcs; qemu runs on regardless)
    if ((r->ds & 0xFFFF) != 0x23 || (r->es & 0xFFFF) != 0x23) finish(0, 11 + 1);   // "bad segment"
    struct task* k = &tasks[cur];
    uint32_t a = r->ebx, b = r->ecx, c = r->edx;
    int ret = 0, gui = k->gui && prog_gui;
    // nobody is logged in yet: the login screen gets to read its own settings, nothing else
    if (cur == prog_wm && !wm_logged && (r->eax == SYS_WRITEFILE || (r->eax == SYS_READFILE && !(ok_str(a) && !strcmp(U(a), "/etc/wm.conf"))))) { r->eax = (uint32_t)-1; paging(cur); return; }
    switch (r->eax) {
        case SYS_EXIT: finish((int)a, 0); break;
        case SYS_WRITE:
            if (!ok_range(a, b)) { ret = -1; break; }
            if (gui) for (uint32_t i = 0; (i += (uint32_t)prog_gui->out(cur, U(a + i), (int)(b - i))) < b; ) to_main();
            else for (uint32_t i = 0; i < b; i++) print_char(U(a)[i]);
            ret = (int)b;
            break;
        case SYS_GETKEY: while ((ret = key_get(k)) < 0) prog_wait(); break;
        case SYS_POLLKEY: ret = key_get(k); if (ret < 0) to_main(); break;   // nothing yet: let others run
        case SYS_SLEEP: { uint32_t until = pit_ticks + (a * PIT_HZ + 999) / 1000; while ((int)(pit_ticks - until) < 0) prog_wait(); break; }
        case SYS_TICKS: ret = (int)(pit_ticks * (1000 / PIT_HZ)); break;
        case SYS_READFILE: {                          // (path, buffer, max) -> bytes, -1 = no such file
            struct FSNode* f = ok_str(a) ? vfs_lookup(U(a)) : 0;
            if (!f || f->is_dir || !ok_range(b, c)) { ret = -1; break; }
            uint32_t n = f->size ? f->size : (uint32_t)strlen(f->data);
            if (n > c) n = c;
            memcpy(U(b), f->data, n);
            ret = (int)n;
            break;
        }
        case SYS_WRITEFILE: {                         // (path, data, length) -> 0, -1 = can't
            if (!ok_str(a) || !ok_range(b, c)) { ret = -1; break; }
            int conf = cur == prog_wm && !strcmp(U(a), "/etc/wm.conf");   // any user may change the desktop's settings
            struct FSNode* f = vfs_lookup(U(a)), *etc = vfs_lookup("/etc");
            if (!f && conf) { if (etc && etc->is_dir) f = vfs_mk_child(etc, "wm.conf", 0); }
            else if (!f) { vfs_touch(U(a)); f = vfs_lookup(U(a)); }
            if (!f || f->is_dir || (!conf && !vfs_can_write(f))) { ret = -1; break; }
            if (!vfs_write(f, U(b), c)) ret = -1;    // out of memory
            break;
        }
        case SYS_CLEAR: if (gui) prog_gui->clear(cur); else clear_screen(); break;
        case SYS_RANDOM: {
            uint32_t lo, hi;
            static uint32_t s = 2463534242u;
            __asm__ volatile("rdtsc" : "=a"(lo), "=d"(hi));
            s ^= lo; s ^= s << 13; s ^= s >> 17; s ^= s << 5;
            ret = (int)(s & 0x7FFFFFFF);
            break;
        }
        case SYS_WINDOW:
            if (!gui || (int)a < 16 || (int)b < 16 || a > 1600 || b > 1200 || !ok_range(c, 1)) { ret = -1; break; }
            ret = prog_gui->win_open(cur, (int)a, (int)b, U(c));
            if (ret == 0) k->win_bytes = a * b * 4;
            break;
        case SYS_PRESENT:
            if (!gui || !k->win_bytes || !ok_range(a, k->win_bytes)) { ret = -1; break; }
            prog_gui->win_show(cur, (const uint32_t*)P(cur, a));
            to_main();                                // one frame per turn: let the desktop draw it
            break;
        case SYS_MOUSE: {
            int x = 0, y = 0;
            if (!gui || !ok_range(a, 4) || !ok_range(b, 4)) { ret = -1; break; }
            ret = prog_gui->win_mouse(cur, &x, &y);
            *(int*)U(a) = x; *(int*)U(b) = y;
            break;
        }
        case SYS_LISTDIR: {
            struct FSNode* f = ok_str(a) ? vfs_lookup(U(a)) : 0;
            if (!f || !f->is_dir || !c || !ok_range(b, c)) { ret = -1; break; }
            char* to = U(b); uint32_t n = 0;
            for (f = f->first_child; f; f = f->next_sibling) {
                uint32_t l = strlen(f->name), all = l + 1 + (uint32_t)f->is_dir;
                if ((uint32_t)ret == n && n + all < c) {   // the first that doesn't fit ends the text
                    memcpy(to + n, f->name, l);
                    if (f->is_dir) to[n + l] = '/';
                    n += all; to[n - 1] = '\n';
                }
                ret += (int)all;
            }
            to[n] = 0;
            break;
        }
        case SYS_MAKEDIR: case SYS_REMOVE: {
            struct FSNode* f = ok_str(a) ? vfs_lookup(U(a)) : 0;
            ret = -1;
            if (!ok_str(a) || !U(a)[0] || !f != (r->eax == SYS_MAKEDIR)) break;
            for (const struct FSNode* d = current_dir; f; d = d->parent) { if (d == f) f = 0; if (d == root_dir) break; }   // not the folder the shell is in
            if (r->eax == SYS_REMOVE) ret = f && vfs_delete(f) ? 0 : -1;
            else { vfs_mkdir(U(a)); if (vfs_lookup(U(a))) ret = 0; }
            break;
        }
        case SYS_TIME: ret = (int)(uint32_t)udiv64((unsigned long long)now_ms(), 1000, 0); break;
        case SYS_GETCWD: {
            const struct FSNode* way[64]; uint32_t n = 0, len = 0;
            for (const struct FSNode* f = current_dir; f != root_dir && n < 64; f = f->parent) { way[n++] = f; len += strlen(f->name) + 1; }
            if (b < 2 || len >= b || !ok_range(a, b)) { ret = -1; break; }
            char* to = U(a);
            if (!n) *to++ = '/';
            while (n) { *to++ = '/'; strcpy(to, way[--n]->name); to += strlen(to); }
            *to = 0;
            ret = len ? (int)len : 1;
            break;
        }
        case SYS_FETCH: ret = ok_range(a, sizeof(struct fetch)) ? sys_fetch((const struct fetch*)U(a)) : -1; break;
        default: ret = cur != prog_wm ? -1 : r->eax > SYS_WM_KILL && r->eax <= SYS_WM_LAST && r->eax != SYS_WM_JOB ? wm_ask(r->eax, a, b, c) : wm_syscall(r->eax, a, b, c);
    }
    r->eax = (uint32_t)ret;
    paging(cur);                                      // back into the program
}

// a cpu fault (bad memory access, divide by zero, a privileged instruction...). while a program is on
// the cpu: end that program. on the main side: a kernel bug, so stop with a message.
void prog_fault(uint32_t vector, uint32_t code, uint32_t eip, uint32_t cs) {
    if (cur >= 0) {
        tasks[cur].fault_eip = eip; tasks[cur].fault_cs = cs; tasks[cur].fault_code = code;
        __asm__ volatile("sti");
        finish(0, (int)vector + 1);
    }
    print("\nkernel fault (cpu exception ");
    char n[4] = { (char)('0' + vector / 10), (char)('0' + vector % 10), ')', 0 };
    print(n);
    print(" at ");
    char h[11] = "0x";
    for (int i = 0; i < 8; i++) h[2 + i] = "0123456789abcdef"[eip >> (28 - 4 * i) & 15];
    h[10] = 0;
    print(h);
    print(" - kittix stopped. restart the pc.\n");
    for (;;) __asm__ volatile("cli; hlt");
}

// stubs: the system call gate (a trap gate open to ring 3), one per cpu exception, and the way into
// a new program (an iret into ring 3 with the frame prog_start leaves on its kernel stack)
__asm__(".globl prog_syscall_stub\n"
        "prog_syscall_stub:\n"
        "  push %ds\n  push %es\n  pusha\n  mov $0x10, %ax\n  mov %ax, %ds\n  mov %ax, %es\n"   // see boot.s: segments
        "  cld\n  push %esp\n  call prog_syscall\n  add $4, %esp\n  popa\n  pop %es\n  pop %ds\n  iret\n"
        ".globl prog_enter_user\n"
        "prog_enter_user:\n"
        "  mov $0x23, %ax\n  mov %ax, %ds\n  mov %ax, %es\n  mov %ax, %fs\n  mov %ax, %gs\n  iret\n"
        ".macro FAULT n, code\n"
        "fault\\n:\n"
        "  .if \\code == 0\n  push $0\n  .endif\n"
        "  push $\\n\n  mov $0x10, %ax\n  mov %ax, %ds\n  mov %ax, %es\n  cld\n  call prog_fault\n"
        ".endm\n"
        "FAULT 0,0\n FAULT 1,0\n FAULT 2,0\n FAULT 3,0\n FAULT 4,0\n FAULT 5,0\n FAULT 6,0\n FAULT 7,0\n"
        "FAULT 8,1\n FAULT 9,0\n FAULT 10,1\n FAULT 11,1\n FAULT 12,1\n FAULT 13,1\n FAULT 14,1\n FAULT 15,0\n"
        "FAULT 16,0\n FAULT 17,1\n FAULT 18,0\n FAULT 19,0\n"
        ".globl prog_fault_table\n"
        "prog_fault_table:\n"
        "  .long fault0, fault1, fault2, fault3, fault4, fault5, fault6, fault7, fault8, fault9\n"
        "  .long fault10, fault11, fault12, fault13, fault14, fault15, fault16, fault17, fault18, fault19\n");
extern void prog_syscall_stub(void), prog_enter_user(void);
extern uint32_t prog_fault_table[20];

// every interrupt kittix has no driver for still needs a handler: an empty gate turns a stray
// interrupt into a protection fault (or worse). irqs 0-15 (vectors 32-47) get acknowledged, except the
// pic's "spurious" irq7 / irq15 (sent when a line drops before it's served), which must not be;
// anything else (an apic left on by the firmware) is ignored.
void irq_other(uint32_t irq) {
    uint8_t isr;
    if (irq < 8) {
        outb(0x20, 0x0B); isr = inb(0x20);            // in-service register: really being served?
        if (irq == 7 && !(isr & 0x80)) return;        // spurious: no eoi
        outb(0x20, 0x20);
    } else {
        outb(0xA0, 0x0B); isr = inb(0xA0);
        if (irq != 15 || (isr & 0x80)) outb(0xA0, 0x20);   // spurious irq15: only the master gets an eoi
        outb(0x20, 0x20);
    }
}
__asm__(".macro IRQ n\n"
        "irq_other\\n:\n  push %ds\n  push %es\n  pusha\n  mov $0x10, %ax\n  mov %ax, %ds\n  mov %ax, %es\n"
        "  cld\n  push $\\n\n  call irq_other\n  add $4, %esp\n  popa\n  pop %es\n  pop %ds\n  iret\n"
        ".endm\n"
        "IRQ 1\n IRQ 2\n IRQ 3\n IRQ 4\n IRQ 5\n IRQ 6\n IRQ 7\n IRQ 8\n IRQ 9\n IRQ 10\n IRQ 11\n IRQ 12\n IRQ 13\n IRQ 14\n IRQ 15\n"
        ".globl irq_other_table\n"
        "irq_other_table:\n"
        "  .long 0, irq_other1, irq_other2, irq_other3, irq_other4, irq_other5, irq_other6, irq_other7\n"
        "  .long irq_other8, irq_other9, irq_other10, irq_other11, irq_other12, irq_other13, irq_other14, irq_other15\n"
        ".globl int_ignore\n"
        "int_ignore:\n  iret\n");
extern uint32_t irq_other_table[16];
extern void int_ignore(void);

void prog_init(void) {
    for (int i = 0; i < 20; i++) idt_set_gate(i, prog_fault_table[i], 0x08, 0x8E);
    idt_set_gate(8, 0, 0x30, 0x85);                   // double fault: a task gate to tss_df
    idt_set_gate(0x80, (uint32_t)prog_syscall_stub, 0x08, 0xEF);   // trap gate, callable from ring 3
    for (int i = 1; i < 16; i++) idt_set_gate(32 + i, irq_other_table[i], 0x08, 0x8E);   // irq0 is the timer's
    for (int i = 48; i < 256; i++) if (i != 0x80) idt_set_gate(i, (uint32_t)int_ignore, 0x08, 0x8E);

    // a known cpu state for paging: uefi firmware and the bootloader can leave long-mode bits set
    // (pae, smep, smap, efer.lme...) that make plain 32-bit paging fault on real pcs. keep only
    // machine checks, and add 4 mb pages.
    uint32_t cr4;
    __asm__ volatile("mov %%cr4, %0" : "=r"(cr4));
    cr4 = (cr4 & (1u << 6)) | (1u << 4);
    __asm__ volatile("mov %0, %%cr4" : : "r"(cr4));
    uint32_t a, b, c, d;
    __asm__ volatile("cpuid" : "=a"(a), "=b"(b), "=c"(c), "=d"(d) : "a"(0x80000000u));
    if (a >= 0x80000001u) {
        __asm__ volatile("cpuid" : "=a"(a), "=b"(b), "=c"(c), "=d"(d) : "a"(0x80000001u));
        if (d & (1u << 29)) {                         // a 64-bit cpu: it has efer; long mode and nx off
            uint32_t lo, hi;
            __asm__ volatile("rdmsr" : "=a"(lo), "=d"(hi) : "c"(0xC0000080u));
            lo &= ~((1u << 8) | (1u << 11));
            __asm__ volatile("wrmsr" : : "a"(lo), "d"(hi), "c"(0xC0000080u));
        }
    }

    // memory for each program: carved off the top of the free block the bootloader reported (never
    // memory it didn't say was free). programs get up to half of it (more ram: more programs at once),
    // and at least 32 mb always stays for the browser
    uint32_t keep = ram_free_size / 2 > (32u << 20) ? ram_free_size / 2 : 32u << 20;
    for (int t = 0; t < PROG_MAX; t++) {
        uint32_t top = (ram_free_base + ram_free_size) & ~((4u << 20) - 1);
        if (top < ram_free_base + keep + PROG_SIZE) break;
        slot_phys[t] = top - PROG_SIZE;
        ram_free_size = slot_phys[t] - ram_free_base;
    }
    // page directories: while a program runs only two things are mapped. its own 16 mb at 64 mb, and
    // the kernel image 1:1 (kernel-only), for the interrupt and system call entry code, stacks and tables.
    // nothing else: no video memory, pci devices or bios areas. a 4 mb page that covers memory of
    // different cache types (ram next to device memory) is undefined behaviour on real cpus and can
    // reset the pc with a machine check; the kernel image is plain ram, so it's safe.
    uint32_t kend = ((uint32_t)_kernel_bss_end + (4u << 20) - 1) >> 22;
    if (kend > PROG_BASE >> 22) kend = PROG_BASE >> 22;    // (the kernel ends far below 64 mb)
    for (int t = 0; t < PROG_MAX; t++)
        for (uint32_t i = 0; i < 1024; i++) {
            if (i >= PROG_BASE >> 22 && i < (PROG_BASE + PROG_SIZE) >> 22) pdir[t][i] = (slot_phys[t] + ((i << 22) - PROG_BASE)) | 0x87;
            else if (i >= KERNEL_AT >> 22 && i < kend) pdir[t][i] = (i << 22) | 0x83;
            else pdir[t][i] = 0;
        }
}

// ---- loading
// the program a command names: "name" is /bin/name (the system's) or else /usr/bin/name (installed),
// anything with a '/' is a path. 0 = none
struct FSNode* prog_find(const char* cmd) {
    static const char* const dirs[] = { "/bin/", "/usr/bin/", "" };
    int has_slash = 0;
    for (const char* c = cmd; *c; c++) if (*c == '/') has_slash = 1;
    for (int d = has_slash ? 2 : 0; d < 3; d++) {
        char path[128];
        int n = 0;
        for (const char* b = dirs[d]; *b; b++) path[n++] = *b;
        for (const char* c = cmd; *c && n < 127; c++) path[n++] = *c;
        path[n] = 0;
        struct FSNode* f = vfs_lookup(path);
        if (f && !f->is_dir && f->size >= 52 && !memcmp(f->data, "\177ELF", 4)) return f;
        if (d == 1) break;
    }
    return 0;
}

static uint32_t rd32(const uint8_t* p) { return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24; }
static uint32_t rd16(const uint8_t* p) { return (uint32_t)p[0] | (uint32_t)p[1] << 8; }

// loads the program into a free task: its number, or -1 with *err saying why
int prog_start(struct FSNode* f, const char* name, const char* args, int gui, const char** err) {
    int t = -1;
    for (int i = 0; i < PROG_MAX; i++) if (!tasks[i].state && slot_phys[i]) { t = i; break; }
    if (t < 0) { *err = slot_phys[0] ? "too many programs running (close one)" : "not enough free memory for programs"; return -1; }
    const uint8_t* e = (const uint8_t*)f->data;
    uint32_t size = f->size;
    if (e[4] != 1 || e[5] != 1 || rd16(e + 16) != 2 || rd16(e + 18) != 3) { *err = "not a 32-bit x86 kittix program"; return -1; }
    uint32_t phoff = rd32(e + 28), phnum = rd16(e + 44), phent = rd16(e + 42), ent = rd32(e + 24);
    if (phoff > size || phnum > 16 || phent < 32 || phoff + phnum * phent > size) { *err = "broken program file"; return -1; }
    memset(P(t, PROG_BASE), 0, 1u << 20);             // the first mb: code, data, small bss
    for (uint32_t i = 0; i < phnum; i++) {
        const uint8_t* ph = e + phoff + i * phent;
        if (rd32(ph) != 1) continue;                  // PT_LOAD only
        uint32_t off = rd32(ph + 4), va = rd32(ph + 8), fsz = rd32(ph + 16), msz = rd32(ph + 20);
        if (fsz > msz || off > size || fsz > size - off || !ok_range(va, msz)) { *err = "program doesn't fit (built for kittix?)"; return -1; }
        memcpy(P(t, va), e + off, fsz);
        memset(P(t, va + fsz), 0, msz - fsz);
    }
    if (!ok_range(ent, 1)) { *err = "program has no valid start"; return -1; }

    // arguments, at the top of the program's memory: "name" then each word of args
    uint32_t top = PROG_BASE + PROG_SIZE, strs = top - 1024, av = strs - 33 * 4;
    uint32_t ac = 0, o = 0;
    #define AV(i) (*(uint32_t*)P(t, av + 4 * (i)))
    #define CH(i) (*(char*)P(t, strs + (i)))
    AV(ac++) = strs;
    for (const char* c = name; *c && o < 900; c++) CH(o++) = *c;
    CH(o++) = 0;
    for (const char* c = args; *c && ac < 32;) {
        while (*c == ' ') c++;
        if (!*c) break;
        AV(ac++) = strs + o;
        while (*c && *c != ' ' && o < 1000) CH(o++) = *c++;
        CH(o++) = 0;
    }
    AV(ac) = 0;
    uint32_t usp = (av - 64) & ~15u;                  // _start(argc, argv), as if called
    *(uint32_t*)P(t, usp + 8) = av;
    *(uint32_t*)P(t, usp + 4) = ac;
    *(uint32_t*)P(t, usp) = 0;

    // its kernel stack: an iret frame into ring 3, under what ctx_switch pops on the first switch
    uint32_t* sp = (uint32_t*)&kstack[t][KSTACK];
    *--sp = 0x23; *--sp = usp; *--sp = 0x202; *--sp = 0x1B; *--sp = ent;   // ss, esp, eflags (if on), cs, eip
    *--sp = (uint32_t)prog_enter_user;
    for (int i = 0; i < 4; i++) *--sp = 0;            // ebp, ebx, esi, edi
    for (uint32_t i = WM_MEM_AT >> 22; i < 1024; i++) pdir[t][i] = 0;   // a window manager had this slot before
    struct task* k = &tasks[t];
    memset(k, 0, sizeof *k);
    k->esp = (uint32_t)sp;
    k->gui = gui;
    k->state = 1;
    return t;
}

// runs task t until it waits or its time is up. 1 = still running
int prog_slice(int t) {
    if (tasks[t].state != 1) return 0;
    __asm__ volatile("cli");                          // no pre-emption half-way through the switch
    cur = t;
    tasks[t].waiting = 0;
    slice_start = pit_ticks;
    tss[1] = (uint32_t)&kstack[t][KSTACK];            // esp0: where the cpu puts its state on an interrupt
    // only the timer may interrupt a program: the ps/2 keyboard and mouse interrupts stay masked. their
    // handlers touch ports 0x60/0x64, which pc firmware often traps (usb keyboards pretending to be
    // ps/2) and handles in system management mode; done while our paging is on, that has reset real
    // pcs. the controller keeps the byte; the desktop reads it as soon as the slice ends.
    uint8_t m1 = inb(0x21), m2 = inb(0xA1);
    outb(0x21, m1 | 0x02);                            // irq1
    outb(0xA1, m2 | 0x10);                            // irq12
    paging(t);
    ctx_switch(&main_esp, tasks[t].esp);
    paging(-1);
    outb(0x21, m1);
    outb(0xA1, m2);
    cur = -1;
    __asm__ volatile("mov $0x10, %%ax\n mov %%ax, %%ds\n mov %%ax, %%es\n sti" : : : "eax");
    return tasks[t].state == 1;
}

int  prog_state(int t) { return tasks[t].state; }
void prog_key(int t, int k) {
    struct task* s = &tasks[t];
    if (k >= wk_shift(KEY_LEFT) && k <= wk_shift(KEY_PGDN)) k -= 100;   // programs only know the plain arrows
    if ((s->khead + 1) % key_max != s->ktail) { s->keys[s->khead] = k; s->khead = (s->khead + 1) % key_max; }
}
void prog_kill(int t) {
    if (tasks[t].state != 1) return;
    tasks[t].state = 2;
    if (fetch_by == t) { net_fetch_stop(); fetch_by = -1; }
}

// how task t ended, in words (0 = normally, exit code 0); frees it. buf: 64 bytes
const char* prog_result(int t, char* buf) {
    static const char* const names[20] = { "divided by zero", "debug", "nmi", "breakpoint", "overflow", "bounds",
        "invalid instruction", "no fpu", "double fault", "", "bad tss", "bad segment", "stack fault",
        "protection fault", "page fault", "", "fpu error", "alignment", "machine check", "simd error" };
    struct task* k = &tasks[t];
    k->state = 0;
    if (k->crashed) {
        strcpy(buf, "program crashed: ");
        strcpy(buf + strlen(buf), names[k->crashed - 1]);
        if (k->crashed == 15 || k->crashed == 14) strcpy(buf + strlen(buf), " (stopped by memory protection)");
        char* o = buf + strlen(buf);                  // where: helps track down a crash
        strcpy(o, (k->fault_cs & 3) ? " at 0x" : " in the kernel at 0x");
        o += strlen(o);
        for (int i = 0; i < 8; i++) *o++ = "0123456789abcdef"[k->fault_eip >> (28 - 4 * i) & 15];
        strcpy(o, " code ");
        o += 6;
        for (int i = 0; i < 4; i++) *o++ = "0123456789abcdef"[k->fault_code >> (12 - 4 * i) & 15];
        *o = 0;
        return buf;
    }
    if (!k->exit_code) return 0;
    strcpy(buf, "program exited with code ");
    int n = k->exit_code < 0 ? -k->exit_code : k->exit_code, l = (int)strlen(buf);
    if (k->exit_code < 0) buf[l++] = '-';
    char d[12]; int i = 0;
    do { d[i++] = (char)('0' + n % 10); n /= 10; } while (n);
    while (i) buf[l++] = d[--i];
    buf[l] = 0;
    return buf;
}

// from the text shell: run it to the end, feeding it the keyboard
void prog_run_here(struct FSNode* f, const char* name, const char* args) {
    const char* err;
    int t = prog_start(f, name, args, 0, &err);
    if (t < 0) { print(name); print(": "); print(err); print("\n"); return; }
    while (prog_slice(t)) {
        uint8_t st = inb(0x64);
        if (st != 0xFF && (st & 1) && !(st & 0x20)) input_feed_key(inb(0x60));   // ps/2 keyboard
        int k;
        while ((k = input_key()) != 0) prog_key(t, k);    // also polls usb
    }
    char buf[160];
    const char* r = prog_result(t, buf);
    if (r) { print(r); print("\n"); }
}
