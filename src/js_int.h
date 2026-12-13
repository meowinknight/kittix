// js_int.h - what js.c (language) and js_lib.c (built-in objects) share. not for other files.
#pragma once
#include "js.h"
#include <stddef.h>

void* memcpy(void* d, const void* s, size_t n);
void* memmove(void* d, const void* s, size_t n);
void* memset(void* d, int c, size_t n);
int memcmp(const void* a, const void* b, size_t n);
size_t strlen(const char* s);

// ---- numbers: fixed point, FB fraction bits. NaN and the infinities are reserved values
#define FB 20
#define ONE (1LL << FB)
#define JNAN ((long long)0x8000000000000000ULL)
#define JINF 0x7FFFFFFFFFFFFFFFLL
#define JNINF (-JINF)
static inline int n_special(long long n) { return n == JNAN || n == JINF || n == JNINF; }
long long n_add(long long a, long long b);
long long n_sub(long long a, long long b);
long long n_mul(long long a, long long b);
long long n_div(long long a, long long b);
long long n_mod(long long a, long long b);
long long n_floor(long long a);
unsigned long long udiv64(unsigned long long n, unsigned long long d, unsigned long long* r);
long long n_parse(const char* s, int len, int* used);   // a number at s; *used = 0 if none
int  n_fmt(long long n, char* out);                       // shortest text, no 0 byte; returns length

// ---- strings: immutable, characters kept apart so += can grow in place
typedef struct JStr { int len; uint32_t hash; const char* p; struct JStr* next; } JStr;

// ---- objects
typedef struct Prop { JStr* k; JsVal v; } Prop;
enum { C_OBJ, C_ARR, C_FUNC, C_NATIVE, C_BOUND, C_HOST, C_ERROR, C_DATE, C_REGEX, C_MAP, C_SET, C_BOX };
struct Node; struct Env;
typedef struct JObj {
    uint8_t cls, is_ctor;
    struct JObj* proto;
    Prop* props; int np, pcap;
    JsVal* items; int len, icap;                      // arrays (and map / set keys)
    JsVal* vals;                                      // map values
    struct Node* fn; struct Env* env;                 // script functions: the code and its closure
    js_native_fn native;
    JsVal bthis, target;                              // bound functions; boxed / date / regex value
    int hkind, hid;                                   // host objects
} JObj;

typedef struct Var { JStr* k; JsVal v; int konst; } Var;
typedef struct Env { struct Env* up; Var* v; int n, cap; int has_this, fn_scope; JsVal thisv; } Env;

// ---- the shared state and helpers
extern JObj *P_obj, *P_fn, *P_arr, *P_str, *P_num, *P_bool, *P_err, *P_date, *P_regex, *P_map, *P_set;
extern JObj *P_typeerr, *P_referr, *P_syntaxerr, *P_rangeerr;
extern JObj* G;                                       // the global object (window)
extern int js_new_call;                               // a native was called with `new`

void* jalloc(uint32_t n);
JStr* str_new(const char* s, int n);
JStr* str_cat(JStr* a, JStr* b);
JStr* intern(const char* s, int n);
JStr* internz(const char* s);
JObj* obj_new(int cls, JObj* proto);
JsVal V_undef(void);
JsVal V_num(long long fixed);
JsVal V_int(long long i);
JsVal V_str(JStr* s);
JsVal V_obj(JObj* o);
JsVal V_bool(int b);
JStr* to_str(JsVal v);
long long to_num(JsVal v);
int to_bool(JsVal v);
long long to_int(JsVal v);                            // whole number (truncated), NaN -> 0
JsVal get_prop(JsVal o, JStr* k);
void set_prop(JsVal o, JStr* k, JsVal v);
JsVal* own_prop(JObj* o, JStr* k);
void def_prop(JObj* o, JStr* k, JsVal v);
void del_prop(JObj* o, JStr* k);
JsVal arr_get(JObj* a, int i);
void arr_set(JObj* a, int i, JsVal v);
void arr_push(JObj* a, JsVal v);
JObj* arr_new(int n);
JsVal call_val(JsVal f, JsVal th, JsVal* a, int n);
int is_callable(JsVal v);
int strict_eq(JsVal a, JsVal b);
JsVal throw_err(JObj* proto, const char* msg);        // sets the pending exception; returns undefined
JsVal throw_type(const char* msg, JStr* what);
int  js_pending(void);                                // an exception is on its way
JStr* key_of(JsVal v);                                // a value as a property name (interned)
void js_fatal(const char* msg);                       // stops all running code at once
JsVal native_fn(const char* name, js_native_fn f, int nargs);
void lib_init(void);                                  // js_lib.c: builds the built-in objects
JsVal json_stringify(JsVal v, int indent);
JStr* typeof_str(JsVal v);
long long rnd_next(void);

JStr* cook(const char* s, int a, int b);              // s[a, b) with its \ escapes decoded
void spread_into(JsVal v, JObj* out);                 // ...v appended to the array out
JStr* date_str(JObj* d);
JsVal math_pow(JsVal th, JsVal* a, int n);

// regex (js_lib.c)
int re_match(JObj* re, const char* s, int len, int start, int* caps);   // caps: 32 start/end pairs (-1 = unset); 1 = found
