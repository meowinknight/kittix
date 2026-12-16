#pragma once
#include "kernel.h"
#include "syscalls.h"
// running programs (src/prog.c): up to PROG_MAX at once, each in its own protected memory
#define PROG_MAX 16                // at most; how many really fit depends on the pc's ram (prog_init)
void gdt_init(void);                                  // kernel and user segments, the tss (before timer_init)
void prog_init(void);                                 // system call and fault handlers, program memory
struct FSNode* prog_find(const char* cmd);            // the program a command names, 0 = none
int  prog_start(struct FSNode* f, const char* name, const char* args, int gui, const char** err);   // task, -1 = *err
int  prog_slice(int t);                               // run task t a little; 1 = still running
int  prog_state(int t);                               // 0 free, 1 running, 2 ended
void prog_key(int t, int k);                          // a key for task t
void prog_kill(int t);                                // ends it; prog_result still has to free it
const char* prog_result(int t, char* buf);            // how it ended (0 = fine), frees the task; buf: 160 bytes
uint32_t prog_phys(int t, uint32_t va);               // a program address, as the unpaged kernel sees it
void prog_run_here(struct FSNode* f, const char* name, const char* args);   // text shell: run to the end
// the desktop's side of a program started from it (gui = 1); called with the task's number
struct prog_hooks {
    int  (*out)(int t, const char* s, int n);         // how many it took: the rest is offered again later
    void (*clear)(int t);
    int  (*win_open)(int t, int w, int h, const char* title);
    void (*win_show)(int t, const uint32_t* px);      // px: already a physical address
    int  (*win_mouse)(int t, int* x, int* y);
};
extern const struct prog_hooks* prog_gui;             // set while the desktop runs
// for wmhost.c, the kernel's side of a window manager that is a program itself
extern int prog_wm;                                   // its task, -1 = none
int  wm_syscall(uint32_t n, uint32_t a, uint32_t b, uint32_t c);   // wmhost.c: the SYS_WM_ calls
extern uint32_t prog_req[4];                          // a call of its that waits for the main side: number (0 = none) and arguments
void prog_wm_start(int t);                            // makes t the window manager, with all free memory at WM_MEM_AT
void prog_wm_answer(int ret);                         // prog_req is done
extern uint32_t prog_wm_mem;                          // how much memory it got
extern int wm_logged;                                 // 0: at the login screen
void* prog_mem(uint32_t va, uint32_t n);              // n bytes at va in the running program's memory (or the window manager's, in prog_req), 0 = not all its own
char* prog_str(uint32_t va);                          // the same for a 0-terminated string
void prog_wait(void);                                 // in a system call: let the others run, nothing to do yet
int  prog_waiting(int t);                             // its last turn ended in prog_wait
