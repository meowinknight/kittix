// js.h - kittix's own small javascript interpreter (js.c, js_lib.c), used by the web browser.
// no outside code. numbers are 64-bit fixed point (20 fraction bits): the kernel has no floats.
// all memory comes from one block given to js_reset(); a new page resets it (no garbage collector).
#pragma once
#include <stdint.h>

struct JStr; struct JObj;
typedef struct JsVal { int t; union { long long n; int b; struct JStr* s; struct JObj* o; } u; } JsVal;
enum { JT_UNDEF, JT_NULL, JT_BOOL, JT_NUM, JT_STR, JT_OBJ };
typedef JsVal (*js_native_fn)(JsVal th, JsVal* a, int n);

// a fresh realm: globals rebuilt, all old values gone
void js_reset(void* mem, uint32_t size, uint32_t seed);
int  js_alive(void);                                     // 0 after js_reset failed or memory ran out

// running code. 0 = ok; otherwise js_errmsg() says what went wrong
int  js_eval(const char* src, int len, JsVal* result);
JsVal js_call_fn(JsVal f, JsVal th, JsVal* a, int n, int* err);
JsVal js_compile_handler(const char* code, int len, int* err);   // function (event) { code }
const char* js_errmsg(void);

// values
JsVal js_undef(void);
JsVal js_null(void);
JsVal js_bool(int b);
JsVal js_int(long long i);
JsVal js_str(const char* s, int n);                      // n < 0: up to the 0 byte
int  js_cstr(JsVal v, char* out, int max);              // converted to text, cut to fit; returns the length
const char* js_chars(JsVal v, int* len);                 // converted to text: its characters (not 0-terminated)
long long js_toint(JsVal v);
int  js_truthy(JsVal v);
int  js_is_fn(JsVal v);
int  js_is_obj(JsVal v);
int  js_same(JsVal a, JsVal b);                          // ===

// objects
JsVal js_obj(void);
JsVal js_arr(void);
void js_push(JsVal arr, JsVal v);
void js_set(JsVal obj, const char* key, JsVal v);
JsVal js_get(JsVal obj, const char* key);
JsVal js_native(const char* name, js_native_fn fn);
JsVal js_global(void);
JsVal js_host(int kind, int id);                         // an object whose properties the host provides
int  js_host_id(JsVal v, int kind);                      // its id, or -1 if v isn't that kind of host object
void js_throw(const char* msg);                          // from a native: throws an Error

// the host (the web browser, wm.c) provides these
int  js_host_get(int kind, int id, const char* key, JsVal* out);    // 1 = handled
int  js_host_set(int kind, int id, const char* key, JsVal v);       // 1 = handled
long long js_host_now_ms(void);                          // milliseconds since 1970 (from the rtc)
void js_host_log(const char* s, int n);                  // console.log
