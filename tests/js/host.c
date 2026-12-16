// host test harness for kittix's js engine (tests/README.md): clang -m32 -Isrc -Idesktop tests/js/host.c desktop/js.c desktop/js_lib.c -o js_host.exe, then js_host.exe tests/js/engine.js
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "js.h"
char stack_bottom[1];   // host: no kernel stack; recursion check effectively off
int js_host_get(int kind, int id, const char* key, JsVal* out) { (void)kind; (void)id; (void)key; (void)out; return 0; }
int js_host_set(int kind, int id, const char* key, JsVal v) { (void)kind; (void)id; (void)key; (void)v; return 0; }
long long js_host_now_ms(void) { return 1797163200000LL; }   // 2026-12-13 12:00:00 utc
void js_host_log(const char* s, int n) { fwrite(s, 1, n, stdout); fputc('\n', stdout); }
int main(int argc, char** argv) {
    char here;
    (void)here;
    FILE* f = fopen(argv[1], "rb");
    static char src[1 << 20];
    int n = (int)fread(src, 1, sizeof src, f);
    fclose(f);
    static char mem[48 << 20];
    js_reset(mem, sizeof mem, 1234);
    JsVal r;
    if (js_eval(src, n, &r)) { printf("ERROR: %s\n", js_errmsg()); return 1; }

    return 0;
}
