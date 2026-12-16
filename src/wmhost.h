// wmhost.h - between wmhost.c (the session: screen, input, programs) and wmcalls.c (everything else it can ask for)
#pragma once
#include "io.h"
extern int wm_mouse, wm_phone;          // a mouse is there; how often a phone connected
int  wm_mode(int w, int h);             // 1 = the screen is w x h now
void wm_pointer(int shape, int speed, int ac);  // -1 = keep
void wm_calls_open(void);
void wm_calls_close(void);
void wm_service(void);                  // answers prog_req
int  wm_job(uint32_t* got);             // 1 = a shell command is running
void wm_job_run(void);
int  wm_fetch_poll(void);
