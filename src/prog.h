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
    void (*out)(int t, const char* s, int n);
    void (*clear)(int t);
    int  (*win_open)(int t, int w, int h, const char* title);
    void (*win_show)(int t, const uint32_t* px);      // px: already a physical address
    int  (*win_mouse)(int t, int* x, int* y);
};
extern const struct prog_hooks* prog_gui;             // set while the desktop runs
