// js.c - kittix's javascript interpreter: memory, numbers, strings, objects, lexer, parser and a
// tree-walking evaluator. built-in objects (Math, JSON, String methods, ...) are in js_lib.c.
// shortcut: no garbage collector: a page's scripts share one memory block that a new page wipes.
//           code that allocates forever (an endless setInterval building strings) eventually stops
//           with "out of memory". a real collector is the upgrade if pages ever need it.
// shortcut: no getters / setters, labels, destructuring, generators, promises; async / await run
//           as plain calls. enough for the small scripts old-style pages carry.
#include "js_int.h"

// ---------------------------------------------------------------- escaping out (fatal errors)
// out of memory, endless loops and runaway recursion stop every running script at once
typedef struct { uint32_t r[6]; } jbuf;
int js_setjmp(jbuf* b) __asm__("js_setjmp") __attribute__((returns_twice));
void js_longjmp(jbuf* b, int v) __asm__("js_longjmp") __attribute__((noreturn));
__asm__(".text\n.globl js_setjmp\njs_setjmp:\n"
        " mov 4(%esp), %eax\n mov %ebx, 0(%eax)\n mov %esi, 4(%eax)\n mov %edi, 8(%eax)\n mov %ebp, 12(%eax)\n"
        " lea 4(%esp), %ecx\n mov %ecx, 16(%eax)\n mov (%esp), %ecx\n mov %ecx, 20(%eax)\n xor %eax, %eax\n ret\n"
        ".globl js_longjmp\njs_longjmp:\n"
        " mov 4(%esp), %edx\n mov 8(%esp), %eax\n mov 0(%edx), %ebx\n mov 4(%edx), %esi\n mov 8(%edx), %edi\n"
        " mov 12(%edx), %ebp\n mov 16(%edx), %esp\n jmp *20(%edx)\n");

static jbuf* jb_top;                                  // innermost entry point (js_eval / js_call_fn)
static char errmsg[160];
static int dead = 1;                                  // no realm yet, or memory ran out
uint32_t js_steps;                                    // work done since the host called in (js_lib.c counts regex work too)
#define steps js_steps
static const uint32_t step_limit = 40000000;
extern char stack_bottom[];                           // boot.s: the kernel stack's low end
static int depth;

static void scpy(char* d, const char* s, int max) { int i = 0; while (s[i] && i < max - 1) { d[i] = s[i]; i++; } d[i] = 0; }
static void scat(char* d, const char* s, int max) { int i = 0; while (d[i]) i++; scpy(d + i, s, max - i); }

void js_fatal(const char* msg) {
    scpy(errmsg, msg, sizeof errmsg);
    if (jb_top) js_longjmp(jb_top, 1);
    dead = 1;                                         // nowhere to go: give up on this realm
    for (;;) { }
}
static void stack_check(void) {
    char here;
    if (&here < stack_bottom + 96 * 1024) js_fatal("RangeError: too much recursion");
}

// ---------------------------------------------------------------- memory
// one block: characters grow up from the bottom, everything else down from the top
static uint8_t *cp, *op, *mem_lo;
static uint8_t scratch[1 << 16];
static uint32_t scratch_at;
static void* no_room(uint32_t n) {                    // out of memory where no script is running: scripts end
    dead = 1;
    if (jb_top) js_fatal("out of memory");
    if (n > sizeof scratch) n = sizeof scratch;       // shortcut: the host only asks for small things outside scripts
    if (scratch_at + n > sizeof scratch) scratch_at = 0;
    void* r = scratch + scratch_at; scratch_at += n;
    memset(r, 0, n);
    return r;
}
void* jalloc(uint32_t n) {
    n = (n + 7) & ~7u;
    if ((uint32_t)(op - cp) < n + 64) return no_room(n);
    op -= n;
    memset(op, 0, n);
    return op;
}
static char* chars(uint32_t n) {
    if ((uint32_t)(op - cp) < n + 64) return (char*)no_room(n);
    char* r = (char*)cp; cp += n;
    return r;
}

// ---------------------------------------------------------------- numbers
unsigned long long udiv64(unsigned long long n, unsigned long long d, unsigned long long* r) {
    if (!(n >> 32) && !(d >> 32)) { uint32_t a = (uint32_t)n, b = (uint32_t)d; if (r) *r = a % b; return a / b; }
    unsigned long long q = 0, rem = 0;
    int i = 63;
    while (i > 0 && !((n >> i) & 1)) i--;
    for (; i >= 0; i--) {
        rem = rem << 1 | ((n >> i) & 1);
        if (rem >= d) { rem -= d; q |= 1ULL << i; }
    }
    if (r) *r = rem;
    return q;
}
static long long n_neg(long long a) { return a == JNAN ? JNAN : a == JINF ? JNINF : a == JNINF ? JINF : -a; }
static unsigned long long uabs(long long a) { return a < 0 ? (unsigned long long)0 - (unsigned long long)a : (unsigned long long)a; }
static long long clampn(unsigned long long mag, int neg) {
    if (mag >= (unsigned long long)JINF) return neg ? JNINF : JINF;
    return neg ? -(long long)mag : (long long)mag;
}
long long n_add(long long a, long long b) {
    if (a == JNAN || b == JNAN) return JNAN;
    if (a == JINF || a == JNINF) return (b == n_neg(a)) ? JNAN : a;
    if (b == JINF || b == JNINF) return b;
    long long r = (long long)((unsigned long long)a + (unsigned long long)b);
    if (a > 0 && b > 0 && r <= 0) return JINF;
    if (a < 0 && b < 0 && r >= 0) return JNINF;
    if (r == JNAN) return JNINF;
    return r;
}
long long n_sub(long long a, long long b) { return n_add(a, n_neg(b)); }
long long n_mul(long long a, long long b) {
    if (a == JNAN || b == JNAN) return JNAN;
    int neg = (a < 0) != (b < 0);
    if (n_special(a) || n_special(b)) { if (!a || !b) return JNAN; return neg ? JNINF : JINF; }
    unsigned long long x = uabs(a), y = uabs(b);
    uint32_t al = (uint32_t)x, ah = (uint32_t)(x >> 32), bl = (uint32_t)y, bh = (uint32_t)(y >> 32);
    unsigned long long ll = (unsigned long long)al * bl, lh = (unsigned long long)al * bh, hl = (unsigned long long)ah * bl, hh = (unsigned long long)ah * bh;
    unsigned long long mid = (ll >> 32) + (uint32_t)lh + (uint32_t)hl;
    unsigned long long lo = (mid << 32) | (uint32_t)ll, hi = hh + (lh >> 32) + (hl >> 32) + (mid >> 32);
    unsigned long long l2 = lo + (1ULL << (FB - 1));    // round to nearest
    if (l2 < lo) hi++;
    if (hi >> (FB - 1)) return neg ? JNINF : JINF;
    return clampn((hi << (64 - FB)) | (l2 >> FB), neg);
}
long long n_div(long long a, long long b) {
    if (a == JNAN || b == JNAN) return JNAN;
    int neg = (a < 0) != (b < 0);
    if (n_special(a)) return n_special(b) ? JNAN : (neg ? JNINF : JINF);
    if (n_special(b)) return 0;
    if (!b) return a ? (a < 0 ? JNINF : JINF) : JNAN;
    if (!(a & (ONE - 1)) && !(b & (ONE - 1))) {       // whole numbers that divide evenly: quick
        long long ai = a >> FB, bi = b >> FB;
        if (ai > -2147483647LL && ai < 2147483647LL && bi > -2147483647LL && bi < 2147483647LL) {
            int x = (int)ai, y = (int)bi;
            if (x % y == 0) return (long long)(x / y) << FB;
        }
    }
    unsigned long long x = uabs(a), y = uabs(b), q = 0, r = 0;
    for (int i = 63 + FB; i >= 0; i--) {              // (x << FB) / y, one bit at a time
        int bit = i >= FB ? (int)((x >> (i - FB)) & 1) : 0;
        r = r << 1 | (unsigned long long)bit;
        if (q >> 62) return neg ? JNINF : JINF;
        q <<= 1;
        if (r >= y) { r -= y; q |= 1; }
    }
    return clampn(q, neg);
}
long long n_mod(long long a, long long b) {
    if (a == JNAN || b == JNAN || n_special(a) || !b) return JNAN;
    if (n_special(b)) return a;
    unsigned long long r;
    udiv64(uabs(a), uabs(b), &r);
    return a < 0 ? -(long long)r : (long long)r;
}
long long n_floor(long long a) { return n_special(a) ? a : (long long)((unsigned long long)a & ~(unsigned long long)(ONE - 1)); }

int n_fmt(long long n, char* out) {
    int k = 0;
    if (n == JNAN) { memcpy(out, "NaN", 3); return 3; }
    if (n == JINF) { memcpy(out, "Infinity", 8); return 8; }
    if (n == JNINF) { memcpy(out, "-Infinity", 9); return 9; }
    unsigned long long x = uabs(n), whole = x >> FB, frac = x & (ONE - 1);
    unsigned long long d = (frac * 1000000ULL + (1ULL << (FB - 1))) >> FB;
    if (d >= 1000000) { whole++; d -= 1000000; }
    if (n < 0 && (whole || d)) out[k++] = '-';
    char t[24]; int tn = 0;
    do { unsigned long long r; whole = udiv64(whole, 10, &r); t[tn++] = (char)('0' + r); } while (whole);
    while (tn) out[k++] = t[--tn];
    if (d) {
        char f[6];
        for (int i = 5; i >= 0; i--) { uint32_t dd = (uint32_t)d; f[i] = (char)('0' + dd % 10); d = dd / 10; }
        int last = 5;
        while (f[last] == '0') last--;
        out[k++] = '.';
        for (int i = 0; i <= last; i++) out[k++] = f[i];
    }
    return k;
}

static int is_digit(int c) { return c >= '0' && c <= '9'; }
static int hexval(int c) { return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 87 : c >= 'A' && c <= 'F' ? c - 55 : -1; }

long long n_parse(const char* s, int len, int* used) {
    int i = 0, neg = 0;
    *used = 0;
    if (i < len && (s[i] == '+' || s[i] == '-')) neg = s[i++] == '-';
    if (len - i >= 8 && !memcmp(s + i, "Infinity", 8)) { *used = i + 8; return neg ? JNINF : JINF; }
    if (i + 1 < len && s[i] == '0' && (s[i + 1] == 'x' || s[i + 1] == 'X' || s[i + 1] == 'b' || s[i + 1] == 'B' || s[i + 1] == 'o' || s[i + 1] == 'O')) {
        int base = (s[i + 1] | 32) == 'x' ? 16 : (s[i + 1] | 32) == 'b' ? 2 : 8, st = i + 2;
        unsigned long long v = 0;
        for (i = st; i < len; i++) {
            if (s[i] == '_') continue;
            int d = hexval(s[i]);
            if (d < 0 || d >= base) break;
            v = v * (unsigned long long)base + (unsigned long long)d;
            if (v >> 43) v = 1ULL << 43;
        }
        if (i == st) return JNAN;
        *used = i;
        return clampn(v << FB, neg);
    }
    unsigned long long whole = 0, fnum = 0, fden = 1;
    int digits = 0, big = 0;
    while (i < len && (is_digit(s[i]) || (s[i] == '_' && digits))) {
        if (s[i] != '_') { whole = whole * 10 + (unsigned long long)(s[i] - '0'); digits++; if (whole >> 43) big = 1; }
        i++;
    }
    if (i < len && s[i] == '.') {
        int st = i++;
        while (i < len && is_digit(s[i])) { if (fden < 1000000000ULL) { fnum = fnum * 10 + (unsigned long long)(s[i] - '0'); fden *= 10; } i++; digits++; }
        if (!digits) { *used = 0; (void)st; return JNAN; }
    }
    if (!digits) return JNAN;
    long long v = big ? JINF : (long long)(whole << FB) + (long long)udiv64(fnum << FB, fden, 0);
    if (i < len && (s[i] == 'e' || s[i] == 'E')) {
        int j = i + 1, eneg = 0, e = 0;
        if (j < len && (s[j] == '+' || s[j] == '-')) eneg = s[j++] == '-';
        if (j < len && is_digit(s[j])) {
            while (j < len && is_digit(s[j])) { if (e < 400) e = e * 10 + s[j] - '0'; j++; }
            i = j;
            for (int k = 0; k < e && v && !n_special(v); k++) v = eneg ? n_div(v, 10 * ONE) : n_mul(v, 10 * ONE);
        }
    }
    if (i < len && s[i] == 'n') i++;                  // bigint suffix: read as a plain number
    *used = i;
    return neg ? n_neg(v) : v;
}

// ---------------------------------------------------------------- strings
static JStr* itab[4096];
JStr* str_new(const char* s, int n) {
    JStr* r = (JStr*)jalloc(sizeof(JStr));
    char* p = chars((uint32_t)n);
    if (n) memcpy(p, s, (uint32_t)n);
    r->len = n; r->p = p;
    return r;
}
JStr* str_cat(JStr* a, JStr* b) {
    if (!b->len) return a;
    if (!a->len) return b;
    JStr* r = (JStr*)jalloc(sizeof(JStr));
    if ((const uint8_t*)a->p + a->len == cp && b->p != a->p) {   // a ends where free space starts: grow it there
        char* p = chars((uint32_t)b->len);
        memcpy(p, b->p, (uint32_t)b->len);
        r->p = a->p;
    } else {
        char* p = chars((uint32_t)(a->len + b->len));
        memcpy(p, a->p, (uint32_t)a->len);
        memcpy(p + a->len, b->p, (uint32_t)b->len);
        r->p = p;
    }
    r->len = a->len + b->len;
    return r;
}
static uint32_t hash(const char* s, int n) { uint32_t h = 2166136261u; for (int i = 0; i < n; i++) h = (h ^ (uint8_t)s[i]) * 16777619u; return h; }
JStr* intern(const char* s, int n) {
    uint32_t h = hash(s, n);
    for (JStr* x = itab[h & 4095]; x; x = x->next) if (x->hash == h && x->len == n && !memcmp(x->p, s, (uint32_t)n)) return x;
    JStr* r = str_new(s, n);
    r->hash = h; r->next = itab[h & 4095]; itab[h & 4095] = r;
    return r;
}
JStr* internz(const char* s) { return intern(s, (int)strlen(s)); }
static JStr* keyify(JStr* s) { return s->hash ? s : intern(s->p, s->len); }   // interned strings have a hash

static JStr *K_length, *K_prototype, *K_constructor, *K_toString, *K_message, *K_name, *K_size, *K_super, *K_undefined,
            *K_var, *K_let, *K_const, *K_function, *K_return, *K_if, *K_else, *K_for, *K_while, *K_do, *K_break, *K_continue,
            *K_new, *K_delete, *K_typeof, *K_instanceof, *K_in, *K_of, *K_this, *K_null, *K_true, *K_false, *K_throw, *K_try,
            *K_catch, *K_finally, *K_switch, *K_case, *K_default, *K_class, *K_extends, *K_void, *K_async, *K_await,
            *K_static, *K_get, *K_set, *K_yield, *K_self, *K_arguments, *K_superkw;

// ---------------------------------------------------------------- values
JsVal V_undef(void) { JsVal v; v.t = JT_UNDEF; v.u.n = 0; return v; }
JsVal V_num(long long n) { JsVal v; v.t = JT_NUM; v.u.n = n; return v; }
JsVal V_int(long long i) { return V_num(i > (1LL << 42) ? JINF : i < -(1LL << 42) ? JNINF : i * ONE); }
JsVal V_str(JStr* s) { JsVal v; v.t = JT_STR; v.u.s = s; return v; }
JsVal V_obj(JObj* o) { JsVal v; v.t = JT_OBJ; v.u.o = o; return v; }
JsVal V_bool(int b) { JsVal v; v.t = JT_BOOL; v.u.n = 0; v.u.b = !!b; return v; }
static JsVal V_null(void) { JsVal v; v.t = JT_NULL; v.u.n = 0; return v; }

JObj *P_obj, *P_fn, *P_arr, *P_str, *P_num, *P_bool, *P_err, *P_date, *P_regex, *P_map, *P_set;
JObj *P_typeerr, *P_referr, *P_syntaxerr, *P_rangeerr;
JObj* G;
int js_new_call;
static Env* genv;                                     // the global scope

JObj* obj_new(int cls, JObj* proto) { JObj* o = (JObj*)jalloc(sizeof(JObj)); o->cls = (uint8_t)cls; o->proto = proto; return o; }
JObj* arr_new(int n) {
    JObj* a = obj_new(C_ARR, P_arr);
    a->icap = n < 4 ? 4 : n;
    a->items = (JsVal*)jalloc((uint32_t)a->icap * sizeof(JsVal));
    return a;
}
static void arr_grow(JObj* a, int need) {
    if (need <= a->icap) return;
    int c = a->icap ? a->icap * 2 : 4;
    if (c < need) c = need;
    JsVal* n = (JsVal*)jalloc((uint32_t)c * sizeof(JsVal));
    if (a->len) memcpy(n, a->items, (uint32_t)a->len * sizeof(JsVal));
    a->items = n; a->icap = c;
}
JsVal arr_get(JObj* a, int i) { return i >= 0 && i < a->len ? a->items[i] : V_undef(); }
void arr_set(JObj* a, int i, JsVal v) {
    if (i < 0) return;
    if (i > 50000000) js_fatal("RangeError: array too long");
    arr_grow(a, i + 1);
    while (a->len <= i) a->items[a->len++] = V_undef();
    a->items[i] = v;
}
void arr_push(JObj* a, JsVal v) { arr_grow(a, a->len + 1); a->items[a->len++] = v; }

JsVal* own_prop(JObj* o, JStr* k) {
    for (int i = 0; i < o->np; i++) if (o->props[i].k == k) return &o->props[i].v;
    return 0;
}
void def_prop(JObj* o, JStr* k, JsVal v) {
    JsVal* x = own_prop(o, k);
    if (x) { *x = v; return; }
    if (o->np == o->pcap) {
        int c = o->pcap ? o->pcap * 2 : 4;
        Prop* n = (Prop*)jalloc((uint32_t)c * sizeof(Prop));
        if (o->np) memcpy(n, o->props, (uint32_t)o->np * sizeof(Prop));
        o->props = n; o->pcap = c;
    }
    o->props[o->np].k = k; o->props[o->np++].v = v;
}
void del_prop(JObj* o, JStr* k) {
    for (int i = 0; i < o->np; i++) if (o->props[i].k == k) { memmove(&o->props[i], &o->props[i + 1], (uint32_t)(o->np - i - 1) * sizeof(Prop)); o->np--; return; }
}
static int key_index(JStr* k) {                       // "12" -> 12, anything else -> -1
    if (!k->len || k->len > 9 || (k->p[0] == '0' && k->len > 1)) return -1;
    int v = 0;
    for (int i = 0; i < k->len; i++) { if (!is_digit(k->p[i])) return -1; v = v * 10 + k->p[i] - '0'; }
    return v;
}

static int cur_line;
static void kcstr(JStr* k, char* out, int max) { int n = k->len < max - 1 ? k->len : max - 1; memcpy(out, k->p, (uint32_t)n); out[n] = 0; }

static int pending;                                   // an exception is on its way
static JsVal pend_val;
int js_pending(void) { return pending; }

static JObj* err_obj(JObj* proto, const char* msg) {
    JObj* e = obj_new(C_ERROR, proto);
    def_prop(e, K_message, V_str(str_new(msg, (int)strlen(msg))));
    return e;
}
JsVal throw_err(JObj* proto, const char* msg) {
    if (!pending) { pending = 1; pend_val = V_obj(err_obj(proto, msg)); def_prop(pend_val.u.o, internz("line"), V_int(cur_line)); }
    return V_undef();
}
JsVal throw_type(const char* msg, JStr* what) {
    char b[140]; b[0] = 0;
    if (what) { char k[64]; kcstr(what, k, sizeof k); scat(b, k, sizeof b); }
    scat(b, msg, sizeof b);
    return throw_err(P_typeerr, b);
}

JsVal get_prop(JsVal v, JStr* k) {
    JObj* o;
    switch (v.t) {
    case JT_STR: {
        if (k == K_length) return V_int(v.u.s->len);
        int i = key_index(k);
        if (i >= 0) return i < v.u.s->len ? V_str(str_new(v.u.s->p + i, 1)) : V_undef();
        o = P_str; break;
    }
    case JT_NUM: o = P_num; break;
    case JT_BOOL: o = P_bool; break;
    case JT_OBJ:
        o = v.u.o;
        if (o->cls == C_ARR) {
            if (k == K_length) return V_int(o->len);
            int i = key_index(k);
            if (i >= 0) return arr_get(o, i);
        } else if (o->cls == C_HOST) {
            char kb[64]; JsVal out;
            kcstr(k, kb, sizeof kb);
            if (js_host_get(o->hkind, o->hid, kb, &out)) return out;
        } else if ((o->cls == C_FUNC || o->cls == C_NATIVE) && k == K_prototype && !own_prop(o, k)) {
            JObj* p = obj_new(C_OBJ, P_obj);
            def_prop(p, K_constructor, v);
            def_prop(o, k, V_obj(p));
            return V_obj(p);
        } else if ((o->cls == C_MAP || o->cls == C_SET) && k == K_size) return V_int(o->len);
        break;
    default:
        return throw_err(P_typeerr, "cannot read properties of undefined or null");
    }
    for (JObj* p = o; p; p = p->proto) { JsVal* x = own_prop(p, k); if (x) return *x; }
    return V_undef();
}
static int has_prop(JObj* o, JStr* k) {
    if (o->cls == C_ARR) { if (k == K_length) return 1; int i = key_index(k); if (i >= 0) return i < o->len; }
    for (JObj* p = o; p; p = p->proto) if (own_prop(p, k)) return 1;
    return 0;
}
void set_prop(JsVal v, JStr* k, JsVal val) {
    if (v.t != JT_OBJ) {
        if (v.t == JT_UNDEF || v.t == JT_NULL) throw_err(P_typeerr, "cannot set properties of undefined or null");
        return;
    }
    JObj* o = v.u.o;
    if (o->cls == C_ARR) {
        if (k == K_length) {
            long long n = to_int(val);
            if (n < 0 || n > 50000000) { throw_err(P_rangeerr, "invalid array length"); return; }
            if (n < o->len) o->len = (int)n; else if (n > o->len) arr_set(o, (int)n - 1, V_undef());
            return;
        }
        int i = key_index(k);
        if (i >= 0) { arr_set(o, i, val); return; }
    } else if (o->cls == C_HOST) {
        char kb[64];
        kcstr(k, kb, sizeof kb);
        if (js_host_set(o->hkind, o->hid, kb, val)) return;
    }
    def_prop(o, k, val);
}

// ---------------------------------------------------------------- conversions
static JStr* S_empty;
static JStr* num_str(long long n) { char b[32]; int l = n_fmt(n, b); return str_new(b, l); }
static JStr* arr_join(JObj* a, JStr* sep);
JStr* date_str(JObj* d);                              // js_lib.c
JStr* to_str(JsVal v) {
    switch (v.t) {
    case JT_UNDEF: return K_undefined;
    case JT_NULL: return K_null;
    case JT_BOOL: return v.u.b ? K_true : K_false;
    case JT_NUM: return num_str(v.u.n);
    case JT_STR: return v.u.s;
    }
    JObj* o = v.u.o;
    if (o->cls == C_ARR) return arr_join(o, internz(","));
    if (o->cls == C_BOX) return to_str(o->target);
    if (o->cls == C_DATE) return date_str(o);
    JsVal f = get_prop(v, K_toString);               // the object's own toString, if it has one
    if (f.t == JT_OBJ && f.u.o->cls != C_NATIVE && is_callable(f)) {
        JsVal r = call_val(f, v, 0, 0);
        if (r.t != JT_OBJ) return to_str(r);
    }
    if (f.t == JT_OBJ && f.u.o->cls == C_NATIVE && f.u.o->native) {   // Error.prototype.toString etc.
        JsVal r = f.u.o->native(v, 0, 0);
        if (r.t == JT_STR) return r.u.s;
    }
    if (o->cls == C_FUNC || o->cls == C_NATIVE || o->cls == C_BOUND) return internz("function () { [code] }");
    if (o->cls == C_HOST) return internz("[object HTMLElement]");
    return internz("[object Object]");
}
static long long str_num(JStr* s) {
    int i = 0, e = s->len;
    while (i < e && (s->p[i] == ' ' || s->p[i] == '\n' || s->p[i] == '\t' || s->p[i] == '\r')) i++;
    while (e > i && (s->p[e - 1] == ' ' || s->p[e - 1] == '\n' || s->p[e - 1] == '\t' || s->p[e - 1] == '\r')) e--;
    if (i == e) return 0;
    int used;
    long long n = n_parse(s->p + i, e - i, &used);
    return used == e - i ? n : JNAN;
}
long long to_num(JsVal v) {
    switch (v.t) {
    case JT_UNDEF: return JNAN;
    case JT_NULL: return 0;
    case JT_BOOL: return v.u.b ? ONE : 0;
    case JT_NUM: return v.u.n;
    case JT_STR: return str_num(v.u.s);
    }
    JObj* o = v.u.o;
    if (o->cls == C_DATE || o->cls == C_BOX) return to_num(o->target);
    if (o->cls == C_ARR) return o->len == 0 ? 0 : o->len == 1 ? to_num(o->items[0]) : JNAN;
    return JNAN;
}
int to_bool(JsVal v) {
    switch (v.t) {
    case JT_UNDEF: case JT_NULL: return 0;
    case JT_BOOL: return v.u.b;
    case JT_NUM: return v.u.n != 0 && v.u.n != JNAN;
    case JT_STR: return v.u.s->len > 0;
    }
    return 1;
}
long long to_int(JsVal v) {
    long long n = to_num(v);
    if (n == JNAN) return 0;
    if (n == JINF) return 1LL << 42;
    if (n == JNINF) return -(1LL << 42);
    return n < 0 ? -(long long)(uabs(n) >> FB) : n >> FB;
}
static int32_t to_i32(JsVal v) { return (int32_t)(uint32_t)(unsigned long long)to_int(v); }
JStr* key_of(JsVal v) {
    if (v.t == JT_STR) return keyify(v.u.s);
    if (v.t == JT_NUM && !(v.u.n & (ONE - 1)) && v.u.n >= 0 && v.u.n < (1000000000LL << FB)) {
        char b[16]; int l = n_fmt(v.u.n, b);
        return intern(b, l);
    }
    return keyify(to_str(v));
}
int is_callable(JsVal v) { return v.t == JT_OBJ && (v.u.o->cls == C_FUNC || v.u.o->cls == C_NATIVE || v.u.o->cls == C_BOUND); }
int strict_eq(JsVal a, JsVal b) {
    if (a.t != b.t) return 0;
    switch (a.t) {
    case JT_UNDEF: case JT_NULL: return 1;
    case JT_BOOL: return a.u.b == b.u.b;
    case JT_NUM: return a.u.n == b.u.n && a.u.n != JNAN;
    case JT_STR: return a.u.s == b.u.s || (a.u.s->len == b.u.s->len && !memcmp(a.u.s->p, b.u.s->p, (uint32_t)a.u.s->len));
    }
    return a.u.o == b.u.o;
}
static int loose_eq(JsVal a, JsVal b) {
    if (a.t == b.t) return strict_eq(a, b);
    if ((a.t == JT_UNDEF || a.t == JT_NULL) && (b.t == JT_UNDEF || b.t == JT_NULL)) return 1;
    if (a.t == JT_UNDEF || a.t == JT_NULL || b.t == JT_UNDEF || b.t == JT_NULL) return 0;
    if (a.t == JT_OBJ && b.t == JT_OBJ) return 0;
    if (a.t == JT_OBJ) a = V_str(to_str(a));
    if (b.t == JT_OBJ) b = V_str(to_str(b));
    if (a.t == JT_STR && b.t == JT_STR) return strict_eq(a, b);
    long long x = to_num(a), y = to_num(b);
    return x == y && x != JNAN;
}
static int str_cmp(JStr* a, JStr* b) {
    int n = a->len < b->len ? a->len : b->len, c = memcmp(a->p, b->p, (uint32_t)n);
    return c ? c : a->len - b->len;
}
JStr* typeof_str(JsVal v) {
    switch (v.t) {
    case JT_UNDEF: return K_undefined;
    case JT_NULL: return internz("object");
    case JT_BOOL: return internz("boolean");
    case JT_NUM: return internz("number");
    case JT_STR: return internz("string");
    }
    return is_callable(v) ? K_function : internz("object");
}
static JStr* arr_join(JObj* a, JStr* sep) {
    JStr* r = S_empty;
    for (int i = 0; i < a->len; i++) {
        if (i) r = str_cat(r, sep);
        if (a->items[i].t != JT_UNDEF && a->items[i].t != JT_NULL) r = str_cat(r, to_str(a->items[i]));
    }
    return r;
}

// ---------------------------------------------------------------- lexer
enum { TK_EOF, TK_NUM, TK_STR, TK_TPL, TK_ID, TK_P, TK_RE };
typedef struct Tok { int t, nl, line, pos, len; uint32_t op; long long num; JStr* s; } Tok;
typedef struct Lex { const char* s; int n, i, line, re_ok; } Lex;
#define P2(a, b) ((uint32_t)(a) | (uint32_t)(b) << 8)
#define P3(a, b, c) (P2(a, b) | (uint32_t)(c) << 16)
#define P4(a, b, c, d) (P3(a, b, c) | (uint32_t)(d) << 24)
static Lex L;
static Tok T;
static jbuf* parse_jb;
static char perr[120];

static void syntax(const char* m) {
    char b[24]; int k = 0, l = T.line;
    char t[12]; int tn = 0;
    do { t[tn++] = (char)('0' + l % 10); l /= 10; } while (l);
    while (tn) b[k++] = t[--tn];
    b[k] = 0;
    scpy(perr, "SyntaxError: ", sizeof perr); scat(perr, m, sizeof perr); scat(perr, " (line ", sizeof perr); scat(perr, b, sizeof perr); scat(perr, ")", sizeof perr);
    js_longjmp(parse_jb, 1);
}
static int id_start(int c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_' || c == '$' || c >= 0x80; }
static int id_part(int c) { return id_start(c) || is_digit(c); }

static void put_utf8(char* o, int* k, uint32_t cp) {
    if (cp < 0x80) o[(*k)++] = (char)cp;
    else if (cp < 0x800) { o[(*k)++] = (char)(0xC0 | cp >> 6); o[(*k)++] = (char)(0x80 | (cp & 63)); }
    else if (cp < 0x10000) { o[(*k)++] = (char)(0xE0 | cp >> 12); o[(*k)++] = (char)(0x80 | ((cp >> 6) & 63)); o[(*k)++] = (char)(0x80 | (cp & 63)); }
    else { o[(*k)++] = (char)(0xF0 | cp >> 18); o[(*k)++] = (char)(0x80 | ((cp >> 12) & 63)); o[(*k)++] = (char)(0x80 | ((cp >> 6) & 63)); o[(*k)++] = (char)(0x80 | (cp & 63)); }
}
// the escapes in s[a, b) decoded (b - a bytes is always enough room)
JStr* cook(const char* s, int a, int b) {
    char* o = (char*)jalloc((uint32_t)(b - a + 1));
    int k = 0;
    for (int i = a; i < b; i++) {
        char c = s[i];
        if (c != '\\' || i + 1 >= b) { o[k++] = c; continue; }
        c = s[++i];
        switch (c) {
        case 'n': o[k++] = '\n'; break;
        case 't': o[k++] = '\t'; break;
        case 'r': o[k++] = '\r'; break;
        case 'b': o[k++] = '\b'; break;
        case 'f': o[k++] = '\f'; break;
        case 'v': o[k++] = '\v'; break;
        case '0': o[k++] = 0; break;
        case '\r': if (i + 1 < b && s[i + 1] == '\n') i++; break;
        case '\n': break;                             // line continuation
        case 'x': if (i + 2 < b && hexval(s[i + 1]) >= 0 && hexval(s[i + 2]) >= 0) { put_utf8(o, &k, (uint32_t)(hexval(s[i + 1]) * 16 + hexval(s[i + 2]))); i += 2; } break;
        case 'u': {
            uint32_t cp = 0;
            if (i + 1 < b && s[i + 1] == '{') { i += 2; while (i < b && s[i] != '}') { if (hexval(s[i]) >= 0) cp = cp * 16 + (uint32_t)hexval(s[i]); i++; } }
            else { for (int j = 0; j < 4 && i + 1 < b && hexval(s[i + 1]) >= 0; j++) cp = cp * 16 + (uint32_t)hexval(s[++i]); }
            if (cp >= 0xD800 && cp < 0xDC00 && i + 6 < b && s[i + 1] == '\\' && s[i + 2] == 'u') {   // surrogate pair
                uint32_t lo = 0;
                for (int j = 0; j < 4; j++) lo = lo * 16 + (uint32_t)(hexval(s[i + 3 + j]) < 0 ? 0 : hexval(s[i + 3 + j]));
                if (lo >= 0xDC00 && lo < 0xE000) { cp = 0x10000 + ((cp - 0xD800) << 10) + (lo - 0xDC00); i += 6; }
            }
            put_utf8(o, &k, cp);
            break;
        }
        default: o[k++] = c;
        }
    }
    return str_new(o, k);
}

static const char* const puncs[] = { ">>>=", "...", "===", "!==", "**=", "<<=", ">>=", ">>>", "&&=", "||=", "?\?=",
    "=>", "==", "!=", "<=", ">=", "&&", "||", "??", "?.", "++", "--", "+=", "-=", "*=", "/=", "%=", "&=", "|=", "^=",
    "<<", ">>", "**", 0 };

static void skip_space(void) {
    const char* s = L.s;
    while (L.i < L.n) {
        char c = s[L.i];
        if (c == '\n') { L.line++; L.i++; T.nl = 1; }
        else if (c == ' ' || c == '\t' || c == '\r' || c == '\f' || c == '\v') L.i++;
        else if ((uint8_t)c == 0xC2 && L.i + 1 < L.n && (uint8_t)s[L.i + 1] == 0xA0) L.i += 2;   // no-break space
        else if ((uint8_t)c == 0xEF && L.i + 2 < L.n && (uint8_t)s[L.i + 1] == 0xBB && (uint8_t)s[L.i + 2] == 0xBF) L.i += 3;   // byte order mark
        else if (c == '/' && L.i + 1 < L.n && s[L.i + 1] == '/') { while (L.i < L.n && s[L.i] != '\n') L.i++; }
        else if (c == '/' && L.i + 1 < L.n && s[L.i + 1] == '*') {
            L.i += 2;
            while (L.i + 1 < L.n && !(s[L.i] == '*' && s[L.i + 1] == '/')) { if (s[L.i] == '\n') { L.line++; T.nl = 1; } L.i++; }
            L.i += 2;
        } else if (c == '<' && L.i + 3 < L.n && s[L.i + 1] == '!' && s[L.i + 2] == '-' && s[L.i + 3] == '-') { while (L.i < L.n && s[L.i] != '\n') L.i++; }   // <!-- old hiding trick
        else if (c == '-' && L.i + 2 < L.n && s[L.i + 1] == '-' && s[L.i + 2] == '>' && T.nl) { while (L.i < L.n && s[L.i] != '\n') L.i++; }
        else break;
    }
}

static void lex_next(void) {
    T.nl = 0;
    skip_space();
    const char* s = L.s;
    T.pos = L.i; T.line = L.line; T.s = 0; T.op = 0;
    if (L.i >= L.n) { T.t = TK_EOF; T.len = 0; return; }
    char c = s[L.i];
    int re_ok = L.re_ok;
    L.re_ok = 0;
    if (id_start((uint8_t)c)) {
        int st = L.i;
        while (L.i < L.n && id_part((uint8_t)s[L.i])) L.i++;
        T.t = TK_ID; T.s = intern(s + st, L.i - st); T.len = L.i - st;
        JStr* k = T.s;
        L.re_ok = k == K_return || k == K_typeof || k == K_case || k == K_do || k == K_else || k == K_in || k == K_of ||
                  k == K_new || k == K_delete || k == K_void || k == K_throw || k == K_instanceof || k == K_yield || k == K_await;
        return;
    }
    if (is_digit(c) || (c == '.' && L.i + 1 < L.n && is_digit(s[L.i + 1]))) {
        int used;
        T.t = TK_NUM; T.num = n_parse(s + L.i, L.n - L.i, &used);
        if (!used) used = 1;
        L.i += used; T.len = used;
        return;
    }
    if (c == '"' || c == '\'') {
        int st = ++L.i;
        while (L.i < L.n && s[L.i] != c) { if (s[L.i] == '\\') L.i++; else if (s[L.i] == '\n') syntax("unterminated string"); L.i++; }
        if (L.i >= L.n) syntax("unterminated string");
        T.t = TK_STR; T.s = cook(s, st, L.i); L.i++;
        T.len = L.i - T.pos;
        return;
    }
    if (c == '`') {                                   // the raw text; the parser splits it at ${ }
        int st = ++L.i, dep = 0;
        while (L.i < L.n) {
            char d = s[L.i];
            if (d == '\\') { L.i += 2; continue; }
            if (d == '\n') L.line++;
            if (!dep && d == '`') break;
            if (d == '$' && L.i + 1 < L.n && s[L.i + 1] == '{') { dep++; L.i += 2; continue; }
            if (dep && d == '{') dep++;
            if (dep && d == '}') dep--;
            if (dep && (d == '"' || d == '\'')) { L.i++; while (L.i < L.n && s[L.i] != d) { if (s[L.i] == '\\') L.i++; L.i++; } }
            L.i++;
        }
        if (L.i >= L.n) syntax("unterminated template");
        T.t = TK_TPL; T.pos = st; T.len = L.i - st; L.i++;
        return;
    }
    if (c == '/' && re_ok) {                          // a regular expression literal
        int st = ++L.i, cls = 0;
        while (L.i < L.n && (cls || s[L.i] != '/')) {
            if (s[L.i] == '\\') L.i++;
            else if (s[L.i] == '[') cls = 1;
            else if (s[L.i] == ']') cls = 0;
            else if (s[L.i] == '\n') syntax("unterminated regular expression");
            L.i++;
        }
        T.t = TK_RE; T.s = str_new(s + st, L.i - st); L.i++;
        int fl = 0;
        while (L.i < L.n && id_part((uint8_t)s[L.i])) { char f = s[L.i++]; fl |= f == 'g' ? 1 : f == 'i' ? 2 : f == 'm' ? 4 : f == 's' ? 8 : 0; }
        T.num = fl; T.len = L.i - T.pos;
        return;
    }
    T.t = TK_P;
    for (int i = 0; puncs[i]; i++) {
        int n = (int)strlen(puncs[i]);
        if (L.i + n <= L.n && !memcmp(s + L.i, puncs[i], (uint32_t)n)) {
            if (n == 2 && puncs[i][0] == '?' && puncs[i][1] == '.' && L.i + 2 < L.n && is_digit(s[L.i + 2])) continue;   // a ? .5 : b
            T.op = 0;
            for (int k = n - 1; k >= 0; k--) T.op = T.op << 8 | (uint8_t)puncs[i][k];
            L.i += n; T.len = n;
            L.re_ok = !(T.op == P2('+', '+') || T.op == P2('-', '-'));
            return;
        }
    }
    T.op = (uint8_t)c; L.i++; T.len = 1;
    L.re_ok = !(c == ')' || c == ']' || c == '}');
}

static int isp(uint32_t op) { return T.t == TK_P && T.op == op; }
static int isk(JStr* k) { return T.t == TK_ID && T.s == k; }
static void expect(uint32_t op, const char* what) { if (!isp(op)) syntax(what); lex_next(); }
static Tok peek(void) { Lex sl = L; Tok st = T; lex_next(); Tok r = T; L = sl; T = st; return r; }

// ---------------------------------------------------------------- syntax tree
enum { N_NUM, N_STR, N_TPL, N_RE, N_ID, N_THIS, N_ARR, N_OBJ, N_PROP, N_FUNC, N_CLASS, N_UNARY, N_UPDATE, N_BIN, N_LOGIC,
       N_COND, N_ASSIGN, N_SEQ, N_CALL, N_NEW, N_MEMBER, N_SPREAD, N_SUPERCALL, N_SUPERMEM, N_LIT,
       N_VAR, N_DECL, N_FUNDECL, N_RETURN, N_IF, N_FOR, N_FORIN, N_WHILE, N_DOWHILE, N_BREAK, N_CONT, N_BLOCK, N_EXPR,
       N_EMPTY, N_THROW, N_TRY, N_SWITCH, N_CASE, N_CLASSDECL };
enum { F_ARROW = 1, F_EXPR = 2, F_CLOSURE = 4, F_REST = 8, F_SCOPE = 16, F_OPT = 32, F_COMP = 64, F_PREFIX = 128 };
typedef struct Node {
    uint8_t k, flags; uint16_t kind;                  // kind: var / let / const, in / of, prop kinds, ...
    uint32_t op; int line;
    struct Node *a, *b, *c, *d;
    struct Node** list; int n;
    JStr* name;
    JsVal v;
    JStr** vars; int nvars;                           // functions: their `var` names
} Node;
enum { K_VAR = 1, K_LET, K_CONST };

static Node* fn_cur;                                  // the function being parsed (collects its vars)
static int fn_made;                                   // functions parsed so far: a loop or block that makes none needs no heap scope
static int no_in;

static Node* mk(int k) { Node* n = (Node*)jalloc(sizeof(Node)); n->k = (uint8_t)k; n->line = T.line; return n; }
typedef struct { Node** p; int n, cap; } NList;
static void nl_add(NList* l, Node* x) {
    if (l->n == l->cap) {
        int c = l->cap ? l->cap * 2 : 4;
        Node** p = (Node**)jalloc((uint32_t)c * sizeof(Node*));
        if (l->n) memcpy(p, l->p, (uint32_t)l->n * sizeof(Node*));
        l->p = p; l->cap = c;
    }
    l->p[l->n++] = x;
}
static void add_var(JStr* k) {
    Node* f = fn_cur;
    for (int i = 0; i < f->nvars; i++) if (f->vars[i] == k) return;
    if ((f->nvars & 7) == 0) {
        JStr** p = (JStr**)jalloc((uint32_t)(f->nvars + 8) * sizeof(JStr*));
        if (f->nvars) memcpy(p, f->vars, (uint32_t)f->nvars * sizeof(JStr*));
        f->vars = p;
    }
    f->vars[f->nvars++] = k;
}

static Node* p_expr(void);
static Node* p_assign(void);
static Node* p_stmt(void);
static Node* p_func(int arrow_params, int is_method);
static Node* p_class(void);

static void semi(void) {
    if (isp(';')) { lex_next(); return; }
    if (isp('}') || T.t == TK_EOF || T.nl) return;
    syntax("missing ; or unexpected token");
}
static JStr* p_name(void) {                           // an identifier (keywords allowed after a dot)
    if (T.t != TK_ID) syntax("name expected");
    JStr* s = T.s;
    lex_next();
    return s;
}

static Node* p_tpl(void) {                            // `text ${expr} text`
    Node* n = mk(N_TPL);
    NList l = { 0, 0, 0 };
    const char* s = L.s;
    int a = T.pos, e = T.pos + T.len, i = a, line = T.line;
    Lex sl = L; Tok st = T;
    while (i <= e) {
        int j = i;
        while (j < e && !(s[j] == '$' && j + 1 < e && s[j + 1] == '{')) { if (s[j] == '\\') j++; j++; }
        if (j > e) j = e;
        Node* part = mk(N_STR); part->v = V_str(cook(s, i, j));
        nl_add(&l, part);
        if (j >= e) break;
        int k = j + 2, dep = 1;                       // the expression: up to its matching }
        while (k < e && dep) {
            if (s[k] == '{') dep++;
            else if (s[k] == '}') { if (!--dep) break; }
            else if (s[k] == '"' || s[k] == '\'' || s[k] == '`') { char q = s[k++]; while (k < e && s[k] != q) { if (s[k] == '\\') k++; k++; } }
            k++;
        }
        L.s = s; L.n = k; L.i = j + 2; L.line = line; L.re_ok = 1;
        lex_next();
        nl_add(&l, p_expr());
        if (T.t != TK_EOF) syntax("bad ${ } in template");
        L = sl; T = st;
        i = k + 1;
    }
    n->list = l.p; n->n = l.n;
    lex_next();
    return n;
}

static Node* p_array(void) {
    Node* n = mk(N_ARR);
    NList l = { 0, 0, 0 };
    lex_next();
    while (!isp(']')) {
        if (isp(',')) { lex_next(); nl_add(&l, 0); continue; }   // a hole
        if (isp(P3('.', '.', '.'))) { lex_next(); Node* sp = mk(N_SPREAD); sp->a = p_assign(); nl_add(&l, sp); }
        else nl_add(&l, p_assign());
        if (!isp(']')) expect(',', "expected , or ]");
    }
    lex_next();
    n->list = l.p; n->n = l.n;
    return n;
}

static Node* p_object(void) {
    Node* n = mk(N_OBJ);
    NList l = { 0, 0, 0 };
    lex_next();
    while (!isp('}')) {
        Node* pr = mk(N_PROP);
        if (isp(P3('.', '.', '.'))) { lex_next(); pr->kind = 3; pr->b = p_assign(); nl_add(&l, pr); if (!isp('}')) expect(',', "expected , or }"); continue; }
        if (isk(K_async) && peek().t != TK_P) lex_next();
        if ((isk(K_get) || isk(K_set)) && (peek().t == TK_ID || peek().t == TK_STR || (peek().t == TK_P && peek().op == '['))) lex_next();   // shortcut: get/set become plain methods
        if (isp('*')) lex_next();
        if (isp('[')) { lex_next(); pr->a = p_assign(); expect(']', "expected ]"); pr->flags |= F_COMP; }
        else if (T.t == TK_ID) { pr->name = T.s; lex_next(); }
        else if (T.t == TK_STR) { pr->name = keyify(T.s); lex_next(); }
        else if (T.t == TK_NUM) { char b[32]; int k = n_fmt(T.num, b); pr->name = intern(b, k); lex_next(); }
        else syntax("bad property name");
        if (isp('(')) { pr->b = p_func(0, 1); }
        else if (isp(':')) { lex_next(); pr->b = p_assign(); }
        else { if (!pr->name) syntax("expected :"); Node* id = mk(N_ID); id->name = pr->name; pr->b = id;
               if (isp('=')) { lex_next(); p_assign(); } }   // { a = 1 } only appears in patterns
        nl_add(&l, pr);
        if (!isp('}')) expect(',', "expected , or }");
    }
    lex_next();
    n->list = l.p; n->n = l.n;
    return n;
}

static int arrow_ahead(void) {                        // T is '(' : is this (params) => ...
    Lex sl = L; Tok st = T;
    int dep = 0, r = 0;
    while (T.t != TK_EOF) {
        if (isp('(') || isp('[') || isp('{')) dep++;
        else if (isp(')') || isp(']') || isp('}')) { if (--dep == 0) { lex_next(); r = isp(P2('=', '>')); break; } }
        lex_next();
    }
    L = sl; T = st;
    return r;
}

static Node* p_primary(void) {
    Node* n;
    switch (T.t) {
    case TK_NUM: n = mk(N_NUM); n->v = V_num(T.num); lex_next(); return n;
    case TK_STR: n = mk(N_STR); n->v = V_str(T.s); lex_next(); return n;
    case TK_TPL: return p_tpl();
    case TK_RE: n = mk(N_RE); n->name = T.s; n->op = (uint32_t)T.num; lex_next(); return n;
    case TK_ID:
        if (isk(K_function)) return p_func(0, 0);
        if (isk(K_class)) return p_class();
        if (isk(K_this)) { lex_next(); return mk(N_THIS); }
        if (isk(K_null)) { n = mk(N_LIT); n->v = V_null(); lex_next(); return n; }
        if (isk(K_true) || isk(K_false)) { n = mk(N_LIT); n->v = V_bool(isk(K_true)); lex_next(); return n; }
        if (isk(K_async)) { Tok p = peek(); if (p.t == TK_ID && p.s == K_function && !p.nl) { lex_next(); return p_func(0, 0); } }
        n = mk(N_ID); n->name = T.s;
        if (T.s == K_arguments && fn_cur && !(fn_cur->flags & F_ARROW)) add_var(T.s);   // shortcut: arrows don't see their parent's arguments
        lex_next(); return n;
    case TK_P:
        if (isp('(')) { lex_next(); Node* e = p_expr(); expect(')', "expected )"); return e; }
        if (isp('[')) return p_array();
        if (isp('{')) return p_object();
    }
    syntax("unexpected token");
    return 0;
}

static void p_args(NList* l) {
    lex_next();
    while (!isp(')')) {
        if (isp(P3('.', '.', '.'))) { lex_next(); Node* sp = mk(N_SPREAD); sp->a = p_assign(); nl_add(l, sp); }
        else nl_add(l, p_assign());
        if (!isp(')')) expect(',', "expected , or )");
    }
    lex_next();
}

static Node* p_member(int allow_call) {
    Node* e;
    if (isk(K_new)) {
        Node* n = mk(N_NEW);
        lex_next();
        if (isp('.')) { lex_next(); p_name(); return mk(N_LIT); }   // new.target: undefined
        n->a = p_member(0);
        NList l = { 0, 0, 0 };
        if (isp('(')) p_args(&l);
        n->list = l.p; n->n = l.n;
        e = n;
    } else if (isk(K_superkw)) {
        lex_next();
        if (isp('(')) { Node* n = mk(N_SUPERCALL); NList l = { 0, 0, 0 }; p_args(&l); n->list = l.p; n->n = l.n; e = n; }
        else { if (isp('.')) lex_next(); else syntax("expected ."); Node* n = mk(N_SUPERMEM); n->name = p_name(); e = n; }
    } else e = p_primary();
    for (;;) {
        if (isp('.')) { lex_next(); Node* m = mk(N_MEMBER); m->a = e; m->name = p_name(); e = m; }
        else if (isp(P2('?', '.'))) {
            lex_next();
            if (isp('(')) { Node* c = mk(N_CALL); c->a = e; c->flags |= F_OPT; NList l = { 0, 0, 0 }; p_args(&l); c->list = l.p; c->n = l.n; e = c; }
            else if (isp('[')) { lex_next(); Node* m = mk(N_MEMBER); m->a = e; m->b = p_expr(); m->flags |= F_COMP | F_OPT; expect(']', "expected ]"); e = m; }
            else { Node* m = mk(N_MEMBER); m->a = e; m->name = p_name(); m->flags |= F_OPT; e = m; }
        } else if (isp('[')) { lex_next(); Node* m = mk(N_MEMBER); m->a = e; m->b = p_expr(); m->flags |= F_COMP; expect(']', "expected ]"); e = m; }
        else if (isp('(') && allow_call) { Node* c = mk(N_CALL); c->a = e; NList l = { 0, 0, 0 }; p_args(&l); c->list = l.p; c->n = l.n; e = c; }
        else if (T.t == TK_TPL && allow_call) { Node* c = mk(N_CALL); c->a = e; NList l = { 0, 0, 0 }; nl_add(&l, p_tpl()); c->list = l.p; c->n = l.n; e = c; }   // tag`x`: called with the joined text
        else break;
    }
    return e;
}

static Node* p_unary(void) {
    if (T.t == TK_P && (T.op == '!' || T.op == '-' || T.op == '+' || T.op == '~')) {
        Node* n = mk(N_UNARY); n->op = T.op; lex_next(); n->a = p_unary(); return n;
    }
    if (isp(P2('+', '+')) || isp(P2('-', '-'))) {
        Node* n = mk(N_UPDATE); n->op = T.op; n->flags |= F_PREFIX; lex_next(); n->a = p_unary(); return n;
    }
    if (isk(K_typeof) || isk(K_void) || isk(K_delete)) {
        Node* n = mk(N_UNARY); n->name = T.s; lex_next(); n->a = p_unary(); return n;
    }
    if (isk(K_await)) { Tok p = peek(); if (!(p.t == TK_P && (p.op == ')' || p.op == ';' || p.op == ',' || p.op == '='))) { lex_next(); return p_unary(); } }
    Node* e = p_member(1);
    if ((isp(P2('+', '+')) || isp(P2('-', '-'))) && !T.nl) { Node* n = mk(N_UPDATE); n->op = T.op; n->a = e; lex_next(); return n; }
    return e;
}

static int binprec(void) {
    if (T.t == TK_ID) return T.s == K_instanceof ? 8 : (T.s == K_in && !no_in) ? 8 : 0;
    if (T.t != TK_P) return 0;
    switch (T.op) {
    case P2('?', '?'): return 1;
    case P2('|', '|'): return 2;
    case P2('&', '&'): return 3;
    case '|': return 4;
    case '^': return 5;
    case '&': return 6;
    case P2('=', '='): case P2('!', '='): case P3('=', '=', '='): case P3('!', '=', '='): return 7;
    case '<': case '>': case P2('<', '='): case P2('>', '='): return 8;
    case P2('<', '<'): case P2('>', '>'): case P3('>', '>', '>'): return 9;
    case '+': case '-': return 10;
    case '*': case '/': case '%': return 11;
    case P2('*', '*'): return 12;
    }
    return 0;
}
static Node* p_binary(int minp) {
    Node* l = p_unary();
    for (;;) {
        int p = binprec();
        if (!p || p < minp) break;
        uint32_t op = T.t == TK_ID ? (T.s == K_in ? P2('i', 'n') : P2('i', 'o')) : T.op;
        lex_next();
        Node* r = p_binary(op == P2('*', '*') ? p : p + 1);
        Node* n = mk(op == P2('&', '&') || op == P2('|', '|') || op == P2('?', '?') ? N_LOGIC : N_BIN);
        n->op = op; n->a = l; n->b = r;
        l = n;
    }
    return l;
}

static int is_assign_op(void) {
    if (T.t != TK_P) return 0;
    switch (T.op) {
    case '=': case P2('+', '='): case P2('-', '='): case P2('*', '='): case P2('/', '='): case P2('%', '='): case P3('*', '*', '='):
    case P3('<', '<', '='): case P3('>', '>', '='): case P4('>', '>', '>', '='): case P2('&', '='): case P2('|', '='): case P2('^', '='):
    case P3('&', '&', '='): case P3('|', '|', '='): case P3('?', '?', '='):
        return 1;
    }
    return 0;
}

static Node* p_assign(void) {
    if (T.t == TK_ID && T.s != K_function && T.s != K_class && T.s != K_new && T.s != K_this) {
        Tok p = peek();
        if (p.t == TK_P && p.op == P2('=', '>')) return p_func(1, 0);
        if (T.s == K_async && !p.nl && (p.t == TK_ID || (p.t == TK_P && p.op == '('))) {
            Lex sl = L; Tok st = T;
            lex_next();
            if ((T.t == TK_ID && peek().t == TK_P && peek().op == P2('=', '>')) || (isp('(') && arrow_ahead())) return p_func(1, 0);
            L = sl; T = st;
        }
    }
    if (isp('(') && arrow_ahead()) return p_func(1, 0);
    Node* l = p_binary(1);
    if (isp('?')) {
        Node* n = mk(N_COND);
        lex_next();
        int ni = no_in; no_in = 0;
        n->a = l; n->b = p_assign();
        no_in = ni;
        expect(':', "expected :");
        n->c = p_assign();
        return n;
    }
    if (is_assign_op()) {
        if (l->k != N_ID && l->k != N_MEMBER) syntax("can't assign to this (destructuring isn't supported)");
        Node* n = mk(N_ASSIGN);
        n->op = T.op; n->a = l;
        lex_next();
        n->b = p_assign();
        return n;
    }
    return l;
}
static Node* p_expr(void) {
    Node* e = p_assign();
    if (!isp(',')) return e;
    Node* n = mk(N_SEQ);
    NList l = { 0, 0, 0 };
    nl_add(&l, e);
    while (isp(',')) { lex_next(); nl_add(&l, p_assign()); }
    n->list = l.p; n->n = l.n;
    return n;
}

// function: `function name(a, b = 1, ...c) { }`, arrows and methods
static Node* p_body(Node* f) {
    Node* save = fn_cur;
    fn_cur = f;
    NList l = { 0, 0, 0 };
    expect('{', "expected {");
    while (!isp('}')) { if (T.t == TK_EOF) syntax("missing }"); nl_add(&l, p_stmt()); }
    lex_next();
    fn_cur = save;
    Node* b = mk(N_BLOCK);
    b->list = l.p; b->n = l.n;
    return b;
}
static void p_params(Node* f) {
    NList l = { 0, 0, 0 };
    expect('(', "expected (");
    while (!isp(')')) {
        Node* p = mk(N_DECL);
        if (isp(P3('.', '.', '.'))) { lex_next(); f->flags |= F_REST; }
        if (T.t != TK_ID) syntax("parameter name expected (destructuring isn't supported)");
        p->name = T.s; lex_next();
        if (isp('=')) { lex_next(); p->a = p_assign(); }
        nl_add(&l, p);
        if (!isp(')')) expect(',', "expected , or )");
    }
    lex_next();
    f->list = l.p; f->n = l.n;
}
static Node* p_func(int arrow, int is_method) {
    Node* f = mk(N_FUNC);
    fn_made++;
    if (fn_cur) fn_cur->flags |= F_CLOSURE;           // the outer function may be captured
    if (arrow) {
        f->flags |= F_ARROW;
        if (isk(K_async)) lex_next();
        if (T.t == TK_ID) { Node* p = mk(N_DECL); p->name = T.s; lex_next(); f->list = (Node**)jalloc(sizeof(Node*)); f->list[0] = p; f->n = 1; }
        else p_params(f);
        expect(P2('=', '>'), "expected =>");
        if (isp('{')) f->b = p_body(f);
        else {
            Node* save = fn_cur; fn_cur = f;
            int ni = no_in; no_in = 0;
            f->b = p_assign(); f->flags |= F_EXPR;
            no_in = ni;
            fn_cur = save;
        }
        return f;
    }
    if (!is_method) {
        lex_next();                                   // `function`
        if (isp('*')) lex_next();                     // shortcut: generators run as plain functions
        if (T.t == TK_ID) { f->name = T.s; lex_next(); }
    }
    p_params(f);
    f->b = p_body(f);
    return f;
}

// class Name extends Base { constructor() {} method() {} static s() {} field = 1; }
static Node* p_class(void) {
    Node* c = mk(N_CLASS);
    fn_made++;
    if (fn_cur) fn_cur->flags |= F_CLOSURE;
    lex_next();
    if (T.t == TK_ID && !isk(K_extends)) { c->name = T.s; lex_next(); }
    if (isk(K_extends)) { lex_next(); c->a = p_member(1); }
    expect('{', "expected {");
    NList l = { 0, 0, 0 };
    while (!isp('}')) {
        if (isp(';')) { lex_next(); continue; }
        Node* m = mk(N_PROP);
        if (isk(K_static) && peek().t != TK_P) { m->kind = 1; lex_next(); }
        else if (isk(K_static) && peek().t == TK_P && peek().op != '(' && peek().op != '=') { m->kind = 1; lex_next(); }
        if (isk(K_async) && peek().t != TK_P) lex_next();
        if ((isk(K_get) || isk(K_set)) && peek().t == TK_ID) lex_next();
        if (isp('*')) lex_next();
        if (isp('#')) lex_next();                     // #private names: kept as plain names
        if (isp('[')) { lex_next(); m->a = p_assign(); expect(']', "expected ]"); m->flags |= F_COMP; }
        else if (T.t == TK_ID || T.t == TK_STR) { m->name = keyify(T.s); lex_next(); }
        else syntax("bad class member");
        if (isp('(')) m->b = p_func(0, 1);
        else {                                        // a field
            m->kind |= 2;
            if (isp('=')) { lex_next(); Node* save = fn_cur; Node dummy; memset(&dummy, 0, sizeof dummy); fn_cur = &dummy; m->b = p_assign(); fn_cur = save; }
            semi();
        }
        nl_add(&l, m);
    }
    lex_next();
    c->list = l.p; c->n = l.n;
    return c;
}

static Node* p_vardecl(int kind) {
    Node* v = mk(N_VAR);
    v->kind = (uint16_t)kind;
    NList l = { 0, 0, 0 };
    do {
        if (isp(',')) lex_next();
        if (T.t != TK_ID) syntax("variable name expected (destructuring isn't supported)");
        Node* d = mk(N_DECL);
        d->name = T.s; lex_next();
        if (kind == K_VAR) add_var(d->name);
        if (isp('=')) { lex_next(); d->a = p_assign(); }
        nl_add(&l, d);
    } while (isp(','));
    v->list = l.p; v->n = l.n;
    return v;
}
static int decl_kind(void) {
    if (isk(K_var)) return K_VAR;
    if (isk(K_const)) return K_CONST;
    if (isk(K_let)) { Tok p = peek(); if (p.t == TK_ID || (p.t == TK_P && (p.op == '[' || p.op == '{'))) return K_LET; }
    return 0;
}

static Node* p_block(void) {
    Node* b = mk(N_BLOCK);
    NList l = { 0, 0, 0 };
    int made = fn_made;
    lex_next();
    while (!isp('}')) {
        if (T.t == TK_EOF) syntax("missing }");
        Node* s = p_stmt();
        if (s->k == N_FUNDECL || s->k == N_CLASSDECL || (s->k == N_VAR && s->kind != K_VAR)) b->flags |= F_SCOPE;
        nl_add(&l, s);
    }
    lex_next();
    b->list = l.p; b->n = l.n;
    if (fn_made != made) b->flags |= F_CLOSURE;
    return b;
}

static Node* p_stmt(void) {
    Node* n;
    int dk;
    if (T.t == TK_P) {
        if (isp('{')) return p_block();
        if (isp(';')) { lex_next(); return mk(N_EMPTY); }
    }
    if (T.t == TK_ID) {
        if ((dk = decl_kind()) != 0) { lex_next(); n = p_vardecl(dk); semi(); return n; }
        if (isk(K_function) || (isk(K_async) && peek().t == TK_ID && peek().s == K_function)) {
            if (isk(K_async)) lex_next();
            n = mk(N_FUNDECL); n->a = p_func(0, 0); n->name = n->a->name;
            if (!n->name) syntax("function name expected");
            return n;
        }
        if (isk(K_class)) { n = mk(N_CLASSDECL); n->a = p_class(); n->name = n->a->name; return n; }
        if (isk(K_if)) {
            n = mk(N_IF); lex_next();
            expect('(', "expected ("); n->a = p_expr(); expect(')', "expected )");
            n->b = p_stmt();
            if (isk(K_else)) { lex_next(); n->c = p_stmt(); }
            return n;
        }
        if (isk(K_while)) { n = mk(N_WHILE); lex_next(); expect('(', "expected ("); n->a = p_expr(); expect(')', "expected )"); n->b = p_stmt(); return n; }
        if (isk(K_do)) {
            n = mk(N_DOWHILE); lex_next(); n->a = p_stmt();
            if (!isk(K_while)) syntax("expected while");
            lex_next(); expect('(', "expected ("); n->b = p_expr(); expect(')', "expected )");
            if (isp(';')) lex_next();
            return n;
        }
        if (isk(K_for)) {
            lex_next();
            if (isk(K_await)) lex_next();
            expect('(', "expected (");
            Node* init = 0;
            int fmade = fn_made;
            int k = decl_kind();
            no_in = 1;
            if (k) {
                lex_next();
                if (T.t == TK_ID && (peek().t == TK_ID && (peek().s == K_in || peek().s == K_of))) {   // for (let x of ...)
                    n = mk(N_FORIN); n->kind = (uint16_t)k;
                    Node* d = mk(N_DECL); d->name = T.s; lex_next();
                    if (k == K_VAR) add_var(d->name);
                    n->a = d;
                    n->op = isk(K_of); lex_next();
                    no_in = 0;
                    n->b = n->op ? p_assign() : p_expr();
                    expect(')', "expected )");
                    n->c = p_stmt();
                    if (fn_made != fmade) n->flags |= F_CLOSURE;
                    return n;
                }
                init = p_vardecl(k);
            } else if (!isp(';')) {
                init = p_expr();
                if (isk(K_in) || isk(K_of)) {
                    if (init->k != N_ID && init->k != N_MEMBER) syntax("bad for-in target");
                    n = mk(N_FORIN); n->a = init;
                    n->op = isk(K_of); lex_next();
                    no_in = 0;
                    n->b = n->op ? p_assign() : p_expr();
                    expect(')', "expected )");
                    n->c = p_stmt();
                    if (fn_made != fmade) n->flags |= F_CLOSURE;
                    return n;
                }
            }
            no_in = 0;
            n = mk(N_FOR);
            int made = fn_made;
            n->a = init;
            expect(';', "expected ;");
            if (!isp(';')) n->b = p_expr();
            expect(';', "expected ;");
            if (!isp(')')) n->c = p_expr();
            expect(')', "expected )");
            n->d = p_stmt();
            if (fn_made != made) n->flags |= F_CLOSURE;
            return n;
        }
        if (isk(K_return)) {
            n = mk(N_RETURN); lex_next();
            if (!isp(';') && !isp('}') && T.t != TK_EOF && !T.nl) n->a = p_expr();
            semi();
            return n;
        }
        if (isk(K_break) || isk(K_continue)) {
            n = mk(isk(K_break) ? N_BREAK : N_CONT); lex_next();
            if (T.t == TK_ID && !T.nl) syntax("labels aren't supported");
            semi();
            return n;
        }
        if (isk(K_throw)) { n = mk(N_THROW); lex_next(); n->a = p_expr(); semi(); return n; }
        if (isk(K_try)) {
            n = mk(N_TRY); lex_next();
            if (!isp('{')) syntax("expected {");
            n->a = p_block();
            if (isk(K_catch)) {
                lex_next();
                if (isp('(')) { lex_next(); if (T.t != TK_ID) syntax("catch name expected"); n->name = T.s; lex_next(); expect(')', "expected )"); }
                if (!isp('{')) syntax("expected {");
                n->b = p_block();
            }
            if (isk(K_finally)) { lex_next(); if (!isp('{')) syntax("expected {"); n->c = p_block(); }
            if (!n->b && !n->c) syntax("expected catch or finally");
            return n;
        }
        if (isk(K_switch)) {
            n = mk(N_SWITCH); lex_next();
            expect('(', "expected ("); n->a = p_expr(); expect(')', "expected )");
            expect('{', "expected {");
            NList cases = { 0, 0, 0 };
            while (!isp('}')) {
                Node* c = mk(N_CASE);
                if (isk(K_case)) { lex_next(); c->a = p_expr(); }
                else if (isk(K_default)) lex_next();
                else syntax("expected case");
                expect(':', "expected :");
                NList body = { 0, 0, 0 };
                while (!isk(K_case) && !isk(K_default) && !isp('}')) { if (T.t == TK_EOF) syntax("missing }"); nl_add(&body, p_stmt()); }
                c->list = body.p; c->n = body.n;
                nl_add(&cases, c);
            }
            lex_next();
            n->list = cases.p; n->n = cases.n;
            return n;
        }
        if (T.t == TK_ID && peek().t == TK_P && peek().op == ':' && !isk(K_default)) syntax("labels aren't supported");
    }
    n = mk(N_EXPR);
    n->a = p_expr();
    semi();
    return n;
}

static Node* parse(const char* src, int len) {
    L.s = src; L.n = len; L.i = 0; L.line = 1; L.re_ok = 1;
    Node* f = mk(N_FUNC);                             // the program: a function with no parameters
    f->flags |= F_CLOSURE;
    fn_cur = f;
    no_in = 0;
    lex_next();
    NList l = { 0, 0, 0 };
    while (T.t != TK_EOF) nl_add(&l, p_stmt());
    Node* b = mk(N_BLOCK);
    b->list = l.p; b->n = l.n;
    f->b = b;
    fn_cur = 0;
    return f;
}

// ---------------------------------------------------------------- scopes
enum { LOCALS = 16 };
static Env* env_new(Env* up) { Env* e = (Env*)jalloc(sizeof(Env)); e->up = up; return e; }
static Var* env_find(Env* e, JStr* k) {
    for (; e; e = e->up) for (int i = 0; i < e->n; i++) if (e->v[i].k == k) return &e->v[i];
    return 0;
}
static Var* env_add(Env* e, JStr* k, JsVal v, int konst) {
    for (int i = 0; i < e->n; i++) if (e->v[i].k == k) { e->v[i].v = v; e->v[i].konst = konst; return &e->v[i]; }
    if (e->n == e->cap) {
        int c = e->cap ? e->cap * 2 : 8;
        Var* n = (Var*)jalloc((uint32_t)c * sizeof(Var));
        if (e->n) memcpy(n, e->v, (uint32_t)e->n * sizeof(Var));
        e->v = n; e->cap = c;
    }
    Var* x = &e->v[e->n++];
    x->k = k; x->v = v; x->konst = konst;
    return x;
}
static Var* env_find_local(Env* e, JStr* k) { for (int i = 0; i < e->n; i++) if (e->v[i].k == k) return &e->v[i]; return 0; }
static int env_on_stack(Env* e) { while (e && !e->fn_scope) e = e->up; return e && e->fn_scope == 2; }

// ---------------------------------------------------------------- evaluation
enum { C_NONE, C_BREAK, C_CONT, C_RET };
static int ctl;                                       // break / continue / return on its way out
static JsVal ret_val;

static JsVal eval(Node* n, Env* e);
static void exec(Node* s, Env* e);
static void exec_list(Node** l, int n, Env* e);

static JObj* make_fn(Node* f, Env* e) {
    JObj* o = obj_new(C_FUNC, P_fn);
    o->fn = f; o->env = e;
    if (f->name) def_prop(o, K_name, V_str(f->name));
    return o;
}

static void hoist_funcs(Node** l, int n, Env* e) {
    for (int i = 0; i < n; i++) if (l[i]->k == N_FUNDECL) env_add(e, l[i]->name, V_obj(make_fn(l[i]->a, e)), 0);
}

static JsVal this_of(Env* e) {
    for (; e; e = e->up) if (e->has_this) return e->thisv;
    return V_obj(G);
}

static JsVal lookup(Env* e, JStr* k) {
    Var* x = env_find(e, k);
    if (x) return x->v;
    JsVal* p = 0;
    for (JObj* o = G; o && !p; o = o->proto) p = own_prop(o, k);
    if (p) return *p;
    char b[80]; kcstr(k, b, 60); scat(b, " is not defined", sizeof b);
    return throw_err(P_referr, b);
}
static void assign_id(Env* e, JStr* k, JsVal v) {
    Var* x = env_find(e, k);
    if (x) { if (x->konst) throw_type(" is a constant", k); else x->v = v; return; }
    def_prop(G, k, v);
}

static JsVal arith(uint32_t op, JsVal a, JsVal b) {
    switch (op) {
    case '+': {
        if (a.t == JT_NUM && b.t == JT_NUM) return V_num(n_add(a.u.n, b.u.n));
        if (a.t == JT_OBJ) a = V_str(to_str(a));
        if (b.t == JT_OBJ) b = V_str(to_str(b));
        if (a.t == JT_STR || b.t == JT_STR) return V_str(str_cat(to_str(a), to_str(b)));
        return V_num(n_add(to_num(a), to_num(b)));
    }
    case '-': return V_num(n_sub(to_num(a), to_num(b)));
    case '*': return V_num(n_mul(to_num(a), to_num(b)));
    case '/': return V_num(n_div(to_num(a), to_num(b)));
    case '%': return V_num(n_mod(to_num(a), to_num(b)));
    case P2('*', '*'): {
        JsVal args[2] = { a, b };
        extern JsVal math_pow(JsVal th, JsVal* a, int n);
        return math_pow(V_undef(), args, 2);
    }
    case '&': return V_int(to_i32(a) & to_i32(b));
    case '|': return V_int(to_i32(a) | to_i32(b));
    case '^': return V_int(to_i32(a) ^ to_i32(b));
    case P2('<', '<'): return V_int((int32_t)((uint32_t)to_i32(a) << (to_i32(b) & 31)));
    case P2('>', '>'): return V_int(to_i32(a) >> (to_i32(b) & 31));
    case P3('>', '>', '>'): return V_int((long long)((uint32_t)to_i32(a) >> (to_i32(b) & 31)));
    case P2('=', '='): return V_bool(loose_eq(a, b));
    case P2('!', '='): return V_bool(!loose_eq(a, b));
    case P3('=', '=', '='): return V_bool(strict_eq(a, b));
    case P3('!', '=', '='): return V_bool(!strict_eq(a, b));
    case '<': case '>': case P2('<', '='): case P2('>', '='): {
        if (a.t == JT_OBJ) a = V_str(to_str(a));
        if (b.t == JT_OBJ) b = V_str(to_str(b));
        int c;
        if (a.t == JT_STR && b.t == JT_STR) c = str_cmp(a.u.s, b.u.s);
        else {
            long long x = to_num(a), y = to_num(b);
            if (x == JNAN || y == JNAN) return V_bool(0);
            c = x < y ? -1 : x > y;
        }
        return V_bool(op == '<' ? c < 0 : op == '>' ? c > 0 : op == P2('<', '=') ? c <= 0 : c >= 0);
    }
    case P2('i', 'n'):
        if (b.t != JT_OBJ) return throw_err(P_typeerr, "'in' needs an object");
        return V_bool(has_prop(b.u.o, key_of(a)));
    case P2('i', 'o'): {
        if (!is_callable(b)) return throw_err(P_typeerr, "right side of instanceof isn't callable");
        if (a.t != JT_OBJ) return V_bool(0);
        JsVal pv = get_prop(b, K_prototype);
        if (pv.t != JT_OBJ) return V_bool(0);
        for (JObj* p = a.u.o->proto; p; p = p->proto) if (p == pv.u.o) return V_bool(1);
        return V_bool(0);
    }
    }
    return V_undef();
}

// arguments, with ...spread expanded, into buf (or arena memory when there are many)
void spread_into(JsVal v, JObj* out) {
    if (v.t == JT_OBJ && (v.u.o->cls == C_ARR || v.u.o->cls == C_SET)) { for (int i = 0; i < v.u.o->len; i++) arr_push(out, v.u.o->items[i]); return; }
    if (v.t == JT_OBJ && v.u.o->cls == C_MAP) {
        for (int i = 0; i < v.u.o->len; i++) { JObj* p = arr_new(2); arr_push(p, v.u.o->items[i]); arr_push(p, v.u.o->vals[i]); arr_push(out, V_obj(p)); }
        return;
    }
    if (v.t == JT_STR) { for (int i = 0; i < v.u.s->len; i++) arr_push(out, V_str(str_new(v.u.s->p + i, 1))); return; }
    throw_err(P_typeerr, "can't spread this value");
}
static int eval_args(Node* n, Env* e, JsVal* buf, int max, JsVal** out) {
    int spread = 0;
    for (int i = 0; i < n->n; i++) if (n->list[i]->k == N_SPREAD) spread = 1;
    if (!spread && n->n <= max) {
        for (int i = 0; i < n->n; i++) { buf[i] = eval(n->list[i], e); if (pending) return 0; }
        *out = buf;
        return n->n;
    }
    JObj* a = arr_new(n->n);
    for (int i = 0; i < n->n; i++) {
        if (n->list[i]->k == N_SPREAD) spread_into(eval(n->list[i]->a, e), a);
        else arr_push(a, eval(n->list[i], e));
        if (pending) return 0;
    }
    *out = a->items;
    return a->len;
}

static JsVal call_script(JObj* o, JsVal th, JsVal* args, int n);
JsVal call_val(JsVal f, JsVal th, JsVal* a, int n) {
    if (!is_callable(f)) return throw_err(P_typeerr, "not a function");
    JObj* o = f.u.o;
    if (o->cls == C_NATIVE) { js_new_call = 0; return o->native(th, a, n); }
    if (o->cls == C_BOUND) {                          // bind()'s own arguments go first
        if (!o->len) return call_val(o->target, o->bthis, a, n);
        JObj* t = arr_new(o->len + n);
        for (int i = 0; i < o->len; i++) arr_push(t, o->items[i]);
        for (int i = 0; i < n; i++) arr_push(t, a[i]);
        return call_val(o->target, o->bthis, t->items, t->len);
    }
    return call_script(o, th, a, n);
}

static JsVal construct(JsVal f, JsVal* args, int n) {
    if (!is_callable(f)) return throw_err(P_typeerr, "not a constructor");
    JObj* fo = f.u.o;
    if (fo->cls == C_NATIVE) { js_new_call = 1; JsVal r = fo->native(V_undef(), args, n); js_new_call = 0; return r; }
    if (fo->cls == C_BOUND) return construct(fo->target, args, n);
    if (fo->fn && (fo->fn->flags & F_ARROW)) return throw_err(P_typeerr, "arrow functions can't be used with new");
    JsVal pv = get_prop(f, K_prototype);
    JObj* inst = obj_new(C_OBJ, pv.t == JT_OBJ ? pv.u.o : P_obj);
    for (JObj* b = fo; b; ) {                          // a class built on Error / Array keeps that kind of object
        JsVal* sup = own_prop(b, K_super);
        if (!sup || sup->t != JT_OBJ) break;
        if (sup->u.o->cls == C_NATIVE) {
            JsVal pp = get_prop(*sup, K_prototype);
            if (pp.t == JT_OBJ && pp.u.o == P_arr) { inst->cls = C_ARR; inst->icap = 0; }
            if (pp.t == JT_OBJ && (pp.u.o == P_err || pp.u.o->proto == P_err)) inst->cls = C_ERROR;
            break;
        }
        b = sup->u.o;
    }
    JsVal r = call_script(fo, V_obj(inst), args, n);
    return r.t == JT_OBJ ? r : V_obj(inst);
}

static JStr* K_fields;
static void init_fields(JObj* cls, JsVal th) {         // a class's own fields, on a new instance
    JsVal* fl = own_prop(cls, K_fields);
    if (!fl || fl->t != JT_OBJ) return;
    Node* c = (Node*)fl->u.o->fn;
    Env* fe = env_new(fl->u.o->env);
    fe->has_this = 1; fe->thisv = th; fe->fn_scope = 1;
    for (int i = 0; i < c->n && !pending; i++) {
        Node* m = c->list[i];
        if (m->kind != 2) continue;
        JsVal v = m->b ? eval(m->b, fe) : V_undef();
        if (pending) return;
        set_prop(th, m->flags & F_COMP ? key_of(eval(m->a, fe)) : m->name, v);
    }
}

static JsVal call_script(JObj* o, JsVal th, JsVal* args, int n) {
    Node* f = o->fn;
    stack_check();
    if (++depth > 400) { depth--; return throw_err(P_rangeerr, "too much recursion"); }
    Env local; Var lv[LOCALS];
    Env* e;
    if (f->flags & F_CLOSURE) { e = env_new(o->env); e->fn_scope = 1; }
    else { memset(&local, 0, sizeof local); e = &local; e->up = o->env; e->v = lv; e->cap = LOCALS; e->fn_scope = 2; }
    if (!(f->flags & F_ARROW)) {
        e->has_this = 1;
        e->thisv = (th.t == JT_UNDEF || th.t == JT_NULL) ? V_obj(G) : th;
        JsVal* sup = own_prop(o, K_super);
        if (o->is_ctor && !(sup && sup->t == JT_OBJ)) init_fields(o, e->thisv);   // a base class: fields before the body
    }
    for (int i = 0; i < f->n; i++) {
        Node* p = f->list[i];
        JsVal v;
        if ((f->flags & F_REST) && i == f->n - 1) {
            JObj* r = arr_new(n > i ? n - i : 0);
            for (int k = i; k < n; k++) arr_push(r, args[k]);
            v = V_obj(r);
        } else {
            v = i < n ? args[i] : V_undef();
            if (v.t == JT_UNDEF && p->a) { v = eval(p->a, e); if (pending) { depth--; return V_undef(); } }
        }
        env_add(e, p->name, v, 0);
    }
    if (!(f->flags & F_ARROW) && f->vars) {           // `arguments`, only when the code mentions it
        for (int i = 0; i < f->nvars; i++) if (f->vars[i] == K_arguments) { JObj* a = arr_new(n); for (int k = 0; k < n; k++) arr_push(a, args[k]); env_add(e, K_arguments, V_obj(a), 0); }
    }
    for (int i = 0; i < f->nvars; i++) if (!env_find_local(e, f->vars[i])) env_add(e, f->vars[i], V_undef(), 0);
    JsVal r = V_undef();
    if (f->flags & F_EXPR) r = eval(f->b, e);
    else {
        hoist_funcs(f->b->list, f->b->n, e);
        exec_list(f->b->list, f->b->n, e);
        if (ctl == C_RET) r = ret_val;
        ctl = C_NONE;
    }
    depth--;
    return pending ? V_undef() : r;
}

static JsVal eval_member_base(Node* n, Env* e, JsVal* obj) {   // n is N_MEMBER: obj = its object, returns the value
    *obj = eval(n->a, e);
    if (pending) return V_undef();
    if ((n->flags & F_OPT) && (obj->t == JT_UNDEF || obj->t == JT_NULL)) return V_undef();
    if (n->flags & F_COMP) {
        JsVal k = eval(n->b, e);
        if (pending) return V_undef();
        if (obj->t == JT_OBJ && obj->u.o->cls == C_ARR && k.t == JT_NUM && !(k.u.n & (ONE - 1)) && k.u.n >= 0) return arr_get(obj->u.o, (int)(k.u.n >> FB));
        if (obj->t == JT_UNDEF || obj->t == JT_NULL) { char b[90]; JStr* ks = to_str(k); kcstr(ks, b, 40); scat(b, " of undefined (cannot read it)", sizeof b); return throw_err(P_typeerr, b); }
        return get_prop(*obj, key_of(k));
    }
    if (obj->t == JT_UNDEF || obj->t == JT_NULL) {
        char b[100]; scpy(b, "cannot read '", sizeof b); char k[40]; kcstr(n->name, k, sizeof k); scat(b, k, sizeof b);
        scat(b, obj->t == JT_UNDEF ? "' of undefined" : "' of null", sizeof b);
        return throw_err(P_typeerr, b);
    }
    return get_prop(*obj, n->name);
}

static void put(Node* t, Env* e, JsVal v) {           // assignment target: a name or obj.key
    if (t->k == N_ID) { assign_id(e, t->name, v); return; }
    JsVal obj = eval(t->a, e);
    if (pending) return;
    if (t->flags & F_COMP) {
        JsVal k = eval(t->b, e);
        if (pending) return;
        if (obj.t == JT_OBJ && obj.u.o->cls == C_ARR && k.t == JT_NUM && !(k.u.n & (ONE - 1)) && k.u.n >= 0) { arr_set(obj.u.o, (int)(k.u.n >> FB), v); return; }
        set_prop(obj, key_of(k), v);
    } else set_prop(obj, t->name, v);
}

static JsVal make_class(Node* c, Env* e) {
    JsVal base = V_undef();
    if (c->a) { base = eval(c->a, e); if (pending) return V_undef(); if (base.t != JT_NULL && !is_callable(base)) return throw_err(P_typeerr, "class extends something that isn't a class"); }
    Env* ce = env_new(e);
    Node* ctor = 0;
    for (int i = 0; i < c->n; i++) if (!c->list[i]->kind && c->list[i]->name == K_constructor) ctor = c->list[i]->b;
    if (!ctor) {                                      // the default constructor: passes everything to the base
        ctor = (Node*)jalloc(sizeof(Node));
        ctor->k = N_FUNC; ctor->line = c->line;
        Node* b = (Node*)jalloc(sizeof(Node)); b->k = N_BLOCK; ctor->b = b;
        if (c->a) {
            Node* p = (Node*)jalloc(sizeof(Node)); p->k = N_DECL; p->name = internz("args");
            ctor->list = (Node**)jalloc(sizeof(Node*)); ctor->list[0] = p; ctor->n = 1; ctor->flags |= F_REST;
            Node* sc = (Node*)jalloc(sizeof(Node)); sc->k = N_SUPERCALL;
            Node* sp = (Node*)jalloc(sizeof(Node)); sp->k = N_SPREAD;
            Node* id = (Node*)jalloc(sizeof(Node)); id->k = N_ID; id->name = p->name; sp->a = id;
            sc->list = (Node**)jalloc(sizeof(Node*)); sc->list[0] = sp; sc->n = 1;
            Node* st = (Node*)jalloc(sizeof(Node)); st->k = N_EXPR; st->a = sc;
            b->list = (Node**)jalloc(sizeof(Node*)); b->list[0] = st; b->n = 1;
        }
    }
    JObj* f = make_fn(ctor, ce);
    f->is_ctor = 1;
    if (c->name) def_prop(f, K_name, V_str(c->name));
    JObj* proto = obj_new(C_OBJ, P_obj);
    def_prop(proto, K_constructor, V_obj(f));
    def_prop(f, K_prototype, V_obj(proto));
    if (c->a && base.t == JT_OBJ) {
        JsVal bp = get_prop(base, K_prototype);
        if (bp.t == JT_OBJ) proto->proto = bp.u.o;
        f->proto = base.u.o;                          // static methods are inherited too
        def_prop(f, K_super, base);
    }
    env_add(ce, K_super, c->a ? base : V_undef(), 1);
    env_add(ce, K_self, V_obj(f), 1);
    if (c->name) env_add(ce, c->name, V_obj(f), 1);
    int has_fields = 0;
    for (int i = 0; i < c->n; i++) {
        Node* m = c->list[i];
        if (m->kind & 2) { if (m->kind == 2) has_fields = 1; else { JsVal v = m->b ? eval(m->b, ce) : V_undef(); def_prop(f, m->flags & F_COMP ? key_of(eval(m->a, ce)) : m->name, v); } continue; }
        if (!m->kind && m->name == K_constructor) continue;
        JStr* k = m->flags & F_COMP ? key_of(eval(m->a, ce)) : m->name;
        if (pending) return V_undef();
        JObj* mf = make_fn(m->b, ce);
        def_prop(m->kind ? f : proto, k, V_obj(mf));
    }
    if (has_fields) { JObj* holder = obj_new(C_OBJ, 0); holder->fn = c; holder->env = ce; def_prop(f, K_fields, V_obj(holder)); }
    return V_obj(f);
}

static JsVal eval_call(Node* n, Env* e) {
    JsVal th = V_undef(), f;
    Node* c = n->a;
    if (c->k == N_MEMBER) {
        f = eval_member_base(c, e, &th);
        if (pending) return V_undef();
        if ((c->flags & F_OPT) && (th.t == JT_UNDEF || th.t == JT_NULL)) return V_undef();
    } else if (c->k == N_SUPERMEM) {
        Var* s = env_find(e, K_super);
        th = this_of(e);
        if (!s || s->v.t != JT_OBJ) return throw_err(P_syntaxerr, "super outside a subclass");
        f = get_prop(get_prop(s->v, K_prototype), c->name);
    } else f = eval(c, e);
    if (pending) return V_undef();
    if ((n->flags & F_OPT) && (f.t == JT_UNDEF || f.t == JT_NULL)) return V_undef();
    JsVal buf[8], *args;
    int na = eval_args(n, e, buf, 8, &args);
    if (pending) return V_undef();
    if (!is_callable(f)) {
        char b[100];
        if (c->k == N_ID || c->k == N_MEMBER) { char k[48]; kcstr(c->name ? c->name : internz("expression"), k, sizeof k); scpy(b, k, sizeof b); scat(b, " is not a function", sizeof b); }
        else scpy(b, "not a function", sizeof b);
        return throw_err(P_typeerr, b);
    }
    if (f.u.o->is_ctor) return throw_err(P_typeerr, "a class needs new");
    return call_val(f, th, args, na);
}

static JsVal eval(Node* n, Env* e) {
    if (pending) return V_undef();
    switch (n->k) {
    case N_NUM: case N_STR: case N_LIT: return n->v;
    case N_ID: return lookup(e, n->name);
    case N_THIS: return this_of(e);
    case N_TPL: {
        JStr* r = S_empty;
        for (int i = 0; i < n->n; i++) { JsVal v = eval(n->list[i], e); if (pending) return V_undef(); r = str_cat(r, to_str(v)); }
        return V_str(r);
    }
    case N_RE: {
        JObj* r = obj_new(C_REGEX, P_regex);
        r->target = V_str(n->name); r->hid = (int)n->op;
        def_prop(r, internz("lastIndex"), V_int(0));
        def_prop(r, internz("source"), V_str(n->name));
        def_prop(r, internz("global"), V_bool(n->op & 1));
        return V_obj(r);
    }
    case N_ARR: {
        JObj* a = arr_new(n->n);
        for (int i = 0; i < n->n; i++) {
            if (!n->list[i]) { arr_push(a, V_undef()); continue; }
            if (n->list[i]->k == N_SPREAD) spread_into(eval(n->list[i]->a, e), a);
            else arr_push(a, eval(n->list[i], e));
            if (pending) return V_undef();
        }
        return V_obj(a);
    }
    case N_OBJ: {
        JObj* o = obj_new(C_OBJ, P_obj);
        for (int i = 0; i < n->n; i++) {
            Node* p = n->list[i];
            if (p->kind == 3) {                       // ...spread
                JsVal s = eval(p->b, e);
                if (s.t == JT_OBJ) {
                    for (int k = 0; k < s.u.o->np; k++) def_prop(o, s.u.o->props[k].k, s.u.o->props[k].v);
                    if (s.u.o->cls == C_ARR) for (int k = 0; k < s.u.o->len; k++) def_prop(o, key_of(V_int(k)), s.u.o->items[k]);
                }
                continue;
            }
            JStr* k = p->flags & F_COMP ? key_of(eval(p->a, e)) : p->name;
            if (pending) return V_undef();
            JsVal v = eval(p->b, e);
            if (pending) return V_undef();
            if (p->b->k == N_FUNC && v.t == JT_OBJ && !own_prop(v.u.o, K_name)) def_prop(v.u.o, K_name, V_str(k));
            def_prop(o, k, v);
        }
        return V_obj(o);
    }
    case N_FUNC: {
        if (!n->name || (n->flags & F_ARROW)) return V_obj(make_fn(n, e));
        Env* ne = env_new(e);                         // a named function expression sees its own name
        JObj* f = make_fn(n, ne);
        env_add(ne, n->name, V_obj(f), 0);
        return V_obj(f);
    }
    case N_CLASS: return make_class(n, e);
    case N_UNARY: {
        if (n->name == K_typeof) {
            if (n->a->k == N_ID && !env_find(e, n->a->name)) {   // typeof of an undeclared name is "undefined"
                int found = 0;
                for (JObj* o = G; o && !found; o = o->proto) found = own_prop(o, n->a->name) != 0;
                if (!found) return V_str(K_undefined);
            }
            JsVal v = eval(n->a, e);
            return pending ? V_undef() : V_str(typeof_str(v));
        }
        if (n->name == K_delete) {
            if (n->a->k != N_MEMBER) return V_bool(1);
            JsVal obj = eval(n->a->a, e);
            if (pending || obj.t != JT_OBJ) return V_bool(1);
            JStr* k = n->a->flags & F_COMP ? key_of(eval(n->a->b, e)) : n->a->name;
            int i = key_index(k);
            if (obj.u.o->cls == C_ARR && i >= 0) { if (i < obj.u.o->len) obj.u.o->items[i] = V_undef(); }
            else del_prop(obj.u.o, k);
            return V_bool(1);
        }
        JsVal v = eval(n->a, e);
        if (pending) return V_undef();
        if (n->name == K_void) return V_undef();
        switch (n->op) {
        case '!': return V_bool(!to_bool(v));
        case '-': return V_num(n_sub(0, to_num(v)));
        case '+': return V_num(to_num(v));
        case '~': return V_int(~to_i32(v));
        }
        return V_undef();
    }
    case N_UPDATE: {
        JsVal old;
        if (n->a->k == N_ID) old = lookup(e, n->a->name);
        else if (n->a->k == N_MEMBER) { JsVal o; old = eval_member_base(n->a, e, &o); }
        else return throw_err(P_syntaxerr, "bad ++ / -- target");
        if (pending) return V_undef();
        long long x = to_num(old), y = n->op == P2('+', '+') ? n_add(x, ONE) : n_sub(x, ONE);
        put(n->a, e, V_num(y));
        return V_num(n->flags & F_PREFIX ? y : x);
    }
    case N_BIN: {
        JsVal a = eval(n->a, e);
        if (pending) return V_undef();
        JsVal b = eval(n->b, e);
        if (pending) return V_undef();
        return arith(n->op, a, b);
    }
    case N_LOGIC: {
        JsVal a = eval(n->a, e);
        if (pending) return V_undef();
        if (n->op == P2('&', '&')) return to_bool(a) ? eval(n->b, e) : a;
        if (n->op == P2('|', '|')) return to_bool(a) ? a : eval(n->b, e);
        return (a.t == JT_UNDEF || a.t == JT_NULL) ? eval(n->b, e) : a;
    }
    case N_COND: { JsVal c = eval(n->a, e); if (pending) return V_undef(); return eval(to_bool(c) ? n->b : n->c, e); }
    case N_ASSIGN: {
        if (n->op == '=') { JsVal v = eval(n->b, e); if (pending) return V_undef(); if (n->b->k == N_FUNC && n->a->k == N_ID && v.t == JT_OBJ && !own_prop(v.u.o, K_name)) def_prop(v.u.o, K_name, V_str(n->a->name)); put(n->a, e, v); return v; }
        JsVal old;
        if (n->a->k == N_ID) old = lookup(e, n->a->name);
        else { JsVal o; old = eval_member_base(n->a, e, &o); }
        if (pending) return V_undef();
        JsVal v;
        if (n->op == P3('&', '&', '=')) { if (!to_bool(old)) return old; v = eval(n->b, e); }
        else if (n->op == P3('|', '|', '=')) { if (to_bool(old)) return old; v = eval(n->b, e); }
        else if (n->op == P3('?', '?', '=')) { if (old.t != JT_UNDEF && old.t != JT_NULL) return old; v = eval(n->b, e); }
        else {
            JsVal r = eval(n->b, e);
            if (pending) return V_undef();
            uint32_t op = n->op & 0xFFFF;             // drop the '='
            if ((op >> 8) == '=') op &= 0xFF;
            else if (n->op == P3('*', '*', '=')) op = P2('*', '*');
            else if (n->op == P3('<', '<', '=')) op = P2('<', '<');
            else if (n->op == P3('>', '>', '=')) op = P2('>', '>');
            else if (n->op == P4('>', '>', '>', '=')) op = P3('>', '>', '>');
            v = arith(op, old, r);
        }
        if (pending) return V_undef();
        put(n->a, e, v);
        return v;
    }
    case N_SEQ: { JsVal v = V_undef(); for (int i = 0; i < n->n && !pending; i++) v = eval(n->list[i], e); return v; }
    case N_CALL: return eval_call(n, e);
    case N_NEW: {
        JsVal f = eval(n->a, e);
        if (pending) return V_undef();
        JsVal buf[8], *args;
        int na = eval_args(n, e, buf, 8, &args);
        if (pending) return V_undef();
        return construct(f, args, na);
    }
    case N_MEMBER: { JsVal o; return eval_member_base(n, e, &o); }
    case N_SUPERCALL: {
        Var* s = env_find(e, K_super);
        if (!s || !is_callable(s->v)) return throw_err(P_syntaxerr, "super() outside a subclass constructor");
        JsVal buf[8], *args;
        int na = eval_args(n, e, buf, 8, &args);
        if (pending) return V_undef();
        JsVal th = this_of(e);
        JObj* b = s->v.u.o;
        if (b->cls == C_NATIVE) {                     // class X extends Error / Array
            JsVal r = b->native(th, args, na);
            if (th.t == JT_OBJ && r.t == JT_OBJ && r.u.o != th.u.o) {
                JObj* t = th.u.o;
                for (int i = 0; i < r.u.o->np; i++) if (!own_prop(t, r.u.o->props[i].k)) def_prop(t, r.u.o->props[i].k, r.u.o->props[i].v);
                if (r.u.o->cls == C_ARR) { t->cls = C_ARR; t->items = r.u.o->items; t->len = r.u.o->len; t->icap = r.u.o->icap; }
            }
        } else {
            JsVal r = call_script(b, th, args, na);
            (void)r;
        }
        Var* me = env_find(e, K_self);               // then this class's own fields
        if (me && me->v.t == JT_OBJ) init_fields(me->v.u.o, th);
        return V_undef();
    }
    case N_SUPERMEM: {
        Var* s = env_find(e, K_super);
        if (!s || s->v.t != JT_OBJ) return throw_err(P_syntaxerr, "super outside a subclass");
        return get_prop(get_prop(s->v, K_prototype), n->name);
    }
    case N_SPREAD: return throw_err(P_syntaxerr, "unexpected ...");
    }
    return V_undef();
}

static Env* block_env(Env* e, Node* s) {              // a scope for let / const inside a block
    if (!(s->flags & F_CLOSURE) || env_on_stack(e)) return 0;   // the caller uses a stack one (nothing can capture it)
    return env_new(e);
}

static void exec_list(Node** l, int n, Env* e) {
    for (int i = 0; i < n && !ctl && !pending; i++) exec(l[i], e);
}

static void declare(Node* d, Env* e, int kind, JsVal v) {
    if (kind == K_VAR) {
        Var* x = env_find(e, d->name);
        if (x) x->v = v; else def_prop(G, d->name, v);
    } else env_add(e, d->name, v, kind == K_CONST);
}

static void for_in_items(JsVal o, JObj* keys) {       // for-in: the keys
    if (o.t == JT_STR) { for (int i = 0; i < o.u.s->len; i++) arr_push(keys, V_str(key_of(V_int(i)))); return; }
    if (o.t != JT_OBJ) return;
    JObj* x = o.u.o;
    if (x->cls == C_ARR) for (int i = 0; i < x->len; i++) arr_push(keys, V_str(key_of(V_int(i))));
    for (JObj* p = x; p && p != P_obj && p != P_arr && p != P_fn; p = p->proto)
        for (int i = 0; i < p->np; i++) if (p->props[i].k->len && p->props[i].k->p[0] != ' ') arr_push(keys, V_str(p->props[i].k));
}

static void exec(Node* s, Env* e) {
    if (++steps > step_limit) js_fatal("the script is taking too long (stopped)");
    cur_line = s->line;
    switch (s->k) {
    case N_EXPR: eval(s->a, e); return;
    case N_VAR:
        for (int i = 0; i < s->n; i++) {
            Node* d = s->list[i];
            if (s->kind == K_VAR && !d->a) continue;  // `var x;` changes nothing
            JsVal v = d->a ? eval(d->a, e) : V_undef();
            if (pending) return;
            if (d->a && d->a->k == N_FUNC && v.t == JT_OBJ && !own_prop(v.u.o, K_name)) def_prop(v.u.o, K_name, V_str(d->name));
            declare(d, e, s->kind, v);
        }
        return;
    case N_FUNDECL: return;                           // hoisted
    case N_CLASSDECL: { JsVal c = make_class(s->a, e); if (!pending) env_add(e, s->name, c, 0); return; }
    case N_RETURN: ret_val = s->a ? eval(s->a, e) : V_undef(); if (!pending) ctl = C_RET; return;
    case N_IF: { JsVal c = eval(s->a, e); if (pending) return; if (to_bool(c)) exec(s->b, e); else if (s->c) exec(s->c, e); return; }
    case N_BLOCK: {
        if (!(s->flags & F_SCOPE)) { exec_list(s->list, s->n, e); return; }
        Env local; Var lv[LOCALS];
        Env* be = block_env(e, s);
        if (!be) { memset(&local, 0, sizeof local); be = &local; be->up = e; be->v = lv; be->cap = LOCALS; }
        hoist_funcs(s->list, s->n, be);
        exec_list(s->list, s->n, be);
        return;
    }
    case N_WHILE:
        for (;;) {
            JsVal c = eval(s->a, e);
            if (pending || !to_bool(c)) return;
            exec(s->b, e);
            if (ctl == C_BREAK) { ctl = C_NONE; return; }
            if (ctl == C_CONT) ctl = C_NONE;
            if (ctl || pending) return;
            if (++steps > step_limit) js_fatal("the script is taking too long (stopped)");
        }
    case N_DOWHILE:
        for (;;) {
            exec(s->a, e);
            if (ctl == C_BREAK) { ctl = C_NONE; return; }
            if (ctl == C_CONT) ctl = C_NONE;
            if (ctl || pending) return;
            JsVal c = eval(s->b, e);
            if (pending || !to_bool(c)) return;
        }
    case N_FOR: {
        Env local; Var lv[LOCALS];
        Env* le = e;
        int lex = s->a && s->a->k == N_VAR && s->a->kind != K_VAR;
        if (lex) {
            le = block_env(e, s);
            if (!le) { memset(&local, 0, sizeof local); le = &local; le->up = e; le->v = lv; le->cap = LOCALS; }
        }
        if (s->a) { if (s->a->k == N_VAR) exec(s->a, le); else eval(s->a, le); }
        if (pending) return;
        for (;;) {
            if (s->b) { JsVal c = eval(s->b, le); if (pending || !to_bool(c)) return; }
            Env* ie = le;
            if (lex && le != &local) {                // each turn gets its own copy, for closures made inside
                ie = env_new(e);
                for (int i = 0; i < le->n; i++) env_add(ie, le->v[i].k, le->v[i].v, le->v[i].konst);
            }
            exec(s->d, ie);
            if (ie != le) for (int i = 0; i < le->n; i++) le->v[i].v = ie->v[i].v;
            if (ctl == C_BREAK) { ctl = C_NONE; return; }
            if (ctl == C_CONT) ctl = C_NONE;
            if (ctl || pending) return;
            if (s->c) { eval(s->c, le); if (pending) return; }
            if (++steps > step_limit) js_fatal("the script is taking too long (stopped)");
        }
    }
    case N_FORIN: {
        JsVal o = eval(s->b, e);
        if (pending) return;
        JObj* items;
        if (s->op) {                                  // for-of: the values
            if (o.t == JT_OBJ && o.u.o->cls == C_ARR) items = o.u.o;
            else { items = arr_new(0); if (o.t == JT_OBJ && o.u.o->cls == C_OBJ) { throw_err(P_typeerr, "object is not iterable"); return; } spread_into(o, items); }
            if (pending) return;
        } else { items = arr_new(0); for_in_items(o, items); }
        Env* ie1 = 0;
        for (int i = 0; i < items->len; i++) {
            JsVal v = items->items[i];
            Env* ie = e;
            if (s->kind == K_LET || s->kind == K_CONST) {
                if ((s->flags & F_CLOSURE) || !ie1) ie1 = env_new(e);   // a fresh scope per pass only if closures may keep it
                ie = ie1; ie->n = 0;
                env_add(ie, s->a->name, v, s->kind == K_CONST);
            }
            else if (s->kind == K_VAR) declare(s->a, e, K_VAR, v);
            else put(s->a, e, v);
            if (pending) return;
            exec(s->c, ie);
            if (ctl == C_BREAK) { ctl = C_NONE; return; }
            if (ctl == C_CONT) ctl = C_NONE;
            if (ctl || pending) return;
        }
        return;
    }
    case N_BREAK: ctl = C_BREAK; return;
    case N_CONT: ctl = C_CONT; return;
    case N_EMPTY: return;
    case N_THROW: { JsVal v = eval(s->a, e); if (!pending) { pending = 1; pend_val = v; } return; }
    case N_TRY: {
        exec(s->a, e);
        if (pending && s->b) {
            JsVal ex = pend_val;
            pending = 0;
            Env* ce = env_new(e);
            if (s->name) env_add(ce, s->name, ex, 0);
            exec(s->b, ce);
        }
        if (s->c) {
            int sc = ctl, sp = pending;
            JsVal sr = ret_val, sv = pend_val;
            ctl = C_NONE; pending = 0;
            exec(s->c, e);
            if (!ctl && !pending) { ctl = sc; pending = sp; ret_val = sr; pend_val = sv; }
        }
        return;
    }
    case N_SWITCH: {
        JsVal d = eval(s->a, e);
        if (pending) return;
        int start = -1;
        for (int i = 0; i < s->n && start < 0; i++) {
            if (!s->list[i]->a) continue;
            JsVal c = eval(s->list[i]->a, e);
            if (pending) return;
            if (strict_eq(d, c)) start = i;
        }
        if (start < 0) for (int i = 0; i < s->n; i++) if (!s->list[i]->a) start = i;
        if (start < 0) return;
        Env* se = env_new(e);
        for (int i = start; i < s->n && !ctl && !pending; i++) exec_list(s->list[i]->list, s->list[i]->n, se);
        if (ctl == C_BREAK) ctl = C_NONE;
        return;
    }
    }
    eval(s, e);
}

// ---------------------------------------------------------------- the host's side
static JsVal last_result;

static void errfrom(JsVal ex) {
    JsVal saved = pend_val;
    int sp = pending;
    pending = 0;
    char b[120];
    if (ex.t == JT_OBJ && ex.u.o->cls == C_ERROR) {
        JStr* nm = to_str(get_prop(ex, K_name)), *msg = to_str(get_prop(ex, K_message));
        kcstr(nm, errmsg, 40); scat(errmsg, ": ", sizeof errmsg);
        kcstr(msg, b, sizeof b); scat(errmsg, b, sizeof errmsg);
        JsVal ln = get_prop(ex, internz("line"));
        if (ln.t == JT_NUM && nm != internz("SyntaxError")) { char t[16]; int k = n_fmt(ln.u.n, t); t[k] = 0; scat(errmsg, " (line ", sizeof errmsg); scat(errmsg, t, sizeof errmsg); scat(errmsg, ")", sizeof errmsg); }
    } else {
        scpy(errmsg, "uncaught exception: ", sizeof errmsg);
        kcstr(to_str(ex), b, sizeof b); scat(errmsg, b, sizeof errmsg);
    }
    pending = 0;
    (void)saved; (void)sp;
}

// every way in from the host goes through here: fatal errors land back on this setjmp
typedef JsVal (*entry_fn)(void* arg);
static int entry(entry_fn f, void* arg, JsVal* out) {
    if (dead) { scpy(errmsg, "scripts are off (out of memory)", sizeof errmsg); return 1; }
    jbuf jb, *prev = jb_top;
    int outer = !prev;
    int sctl = ctl, sdepth = depth, spend = pending;
    JsVal sret = ret_val, spv = pend_val;
    if (outer) steps = 0;
    jb_top = &jb;
    if (js_setjmp(&jb)) {                             // a fatal error
        jb_top = prev;
        if (prev) js_longjmp(prev, 1);                // stop the outer code too
        ctl = C_NONE; depth = 0; pending = 0;
        return 1;
    }
    ctl = C_NONE; pending = 0;
    JsVal r = f(arg);
    int bad = pending;
    if (bad) errfrom(pend_val);
    jb_top = prev;
    ctl = sctl; depth = sdepth; pending = spend; ret_val = sret; pend_val = spv;
    if (out) *out = r;
    return bad;
}

struct evarg { const char* s; int n; };
static JsVal do_eval(void* a) {
    struct evarg* ea = (struct evarg*)a;
    jbuf pj, *save = parse_jb;
    parse_jb = &pj;
    if (js_setjmp(&pj)) { parse_jb = save; return throw_err(P_syntaxerr, perr + 13); }   // perr minus "SyntaxError: "
    Node* prog = parse(ea->s, ea->n);
    parse_jb = save;
    // a script's top-level var and function declarations are properties of the global object (window.f),
    // as in browsers; let / const / class stay in genv
    for (int i = 0; i < prog->nvars; i++) if (!env_find(genv, prog->vars[i]) && !own_prop(G, prog->vars[i])) def_prop(G, prog->vars[i], V_undef());
    for (int i = 0; i < prog->b->n; i++) {
        Node* f = prog->b->list[i];
        if (f->k != N_FUNDECL) continue;
        JsVal fn = V_obj(make_fn(f->a, genv));
        if (env_find(genv, f->name)) env_add(genv, f->name, fn, 0); else def_prop(G, f->name, fn);
    }
    last_result = V_undef();
    for (int i = 0; i < prog->b->n && !pending; i++) {
        Node* s = prog->b->list[i];
        if (s->k == N_EXPR) { last_result = eval(s->a, genv); cur_line = s->line; }
        else exec(s, genv);
        if (ctl) ctl = C_NONE;                        // a stray break / return at the top
    }
    return last_result;
}
int js_eval(const char* src, int len, JsVal* result) {
    struct evarg a = { src, len };
    return entry(do_eval, &a, result);
}

struct callarg { JsVal f, th; JsVal* a; int n; };
static JsVal do_call(void* p) { struct callarg* c = (struct callarg*)p; return call_val(c->f, c->th, c->a, c->n); }
JsVal js_call_fn(JsVal f, JsVal th, JsVal* a, int n, int* err) {
    struct callarg c = { f, th, a, n };
    JsVal r = V_undef();
    int bad = entry(do_call, &c, &r);
    if (err) *err = bad;
    return r;
}

JsVal js_compile_handler(const char* code, int len, int* err) {
    static const char pre[] = "(function (event) {\n", post[] = "\n})";
    if (dead) { scpy(errmsg, "scripts are off (out of memory)", sizeof errmsg); *err = 1; return V_undef(); }
    char* b = (char*)jalloc((uint32_t)(len + sizeof pre + sizeof post));
    memcpy(b, pre, sizeof pre - 1);
    memcpy(b + sizeof pre - 1, code, (uint32_t)len);
    memcpy(b + sizeof pre - 1 + len, post, sizeof post);
    JsVal r = V_undef();
    *err = js_eval(b, (int)(len + sizeof pre + sizeof post - 2), &r);
    return r;
}
const char* js_errmsg(void) { return errmsg; }

static void make_keys(void) {
    K_length = internz("length"); K_prototype = internz("prototype"); K_constructor = internz("constructor");
    K_toString = internz("toString"); K_message = internz("message"); K_name = internz("name"); K_size = internz("size");
    K_super = internz(" super"); K_undefined = internz("undefined"); K_arguments = internz("arguments"); K_superkw = internz("super");
    K_var = internz("var"); K_let = internz("let"); K_const = internz("const"); K_function = internz("function");
    K_return = internz("return"); K_if = internz("if"); K_else = internz("else"); K_for = internz("for"); K_while = internz("while");
    K_do = internz("do"); K_break = internz("break"); K_continue = internz("continue"); K_new = internz("new");
    K_delete = internz("delete"); K_typeof = internz("typeof"); K_instanceof = internz("instanceof"); K_in = internz("in");
    K_of = internz("of"); K_this = internz("this"); K_null = internz("null"); K_true = internz("true"); K_false = internz("false");
    K_throw = internz("throw"); K_try = internz("try"); K_catch = internz("catch"); K_finally = internz("finally");
    K_switch = internz("switch"); K_case = internz("case"); K_default = internz("default"); K_class = internz("class");
    K_extends = internz("extends"); K_void = internz("void"); K_async = internz("async"); K_await = internz("await");
    K_static = internz("static"); K_get = internz("get"); K_set = internz("set"); K_yield = internz("yield");
    K_self = internz(" class"); K_fields = internz(" fields");
    S_empty = str_new("", 0);
}

static JsVal do_init(void* a) { (void)a; lib_init(); return V_undef(); }
static uint32_t seed_v;
long long rnd_next(void) {                            // xorshift, 20 random bits: a number in [0, 1)
    seed_v ^= seed_v << 13; seed_v ^= seed_v >> 17; seed_v ^= seed_v << 5;
    return (long long)(seed_v >> 12);
}
void js_reset(void* mem, uint32_t size, uint32_t seed) {
    mem_lo = (uint8_t*)mem;
    cp = mem_lo; op = mem_lo + size;
    memset(itab, 0, sizeof itab);
    jb_top = 0; ctl = C_NONE; pending = 0; depth = 0;
    seed_v = seed ? seed : 2463534242u;
    dead = 0;
    if (size < (1u << 20)) { dead = 1; return; }
    make_keys();
    P_obj = obj_new(C_OBJ, 0);
    P_fn = obj_new(C_OBJ, P_obj);
    G = obj_new(C_OBJ, P_obj);
    genv = env_new(0);
    genv->has_this = 1; genv->thisv = V_obj(G); genv->fn_scope = 1;
    if (entry(do_init, 0, 0)) dead = 1;
}
int js_alive(void) { return !dead; }

// ---- the public value helpers
JsVal js_undef(void) { return V_undef(); }
JsVal js_null(void) { return V_null(); }
JsVal js_bool(int b) { return V_bool(b); }
JsVal js_int(long long i) { return V_int(i); }
JsVal js_str(const char* s, int n) { if (dead) return V_undef(); return V_str(str_new(s, n < 0 ? (int)strlen(s) : n)); }
const char* js_chars(JsVal v, int* len) { JStr* s = to_str(v); *len = s->len; return s->p; }
int js_cstr(JsVal v, char* out, int max) {
    int n; const char* p = js_chars(v, &n);
    if (n > max - 1) n = max - 1;
    memcpy(out, p, (uint32_t)n); out[n] = 0;
    return n;
}
long long js_toint(JsVal v) { return to_int(v); }
int js_truthy(JsVal v) { return to_bool(v); }
int js_is_fn(JsVal v) { return is_callable(v); }
int js_is_obj(JsVal v) { return v.t == JT_OBJ; }
int js_same(JsVal a, JsVal b) { return strict_eq(a, b); }
JsVal js_obj(void) { return V_obj(obj_new(C_OBJ, P_obj)); }
JsVal js_arr(void) { return V_obj(arr_new(4)); }
void js_push(JsVal a, JsVal v) { if (a.t == JT_OBJ && a.u.o->cls == C_ARR) arr_push(a.u.o, v); }
void js_set(JsVal o, const char* k, JsVal v) { if (o.t == JT_OBJ) def_prop(o.u.o, internz(k), v); }
JsVal js_get(JsVal o, const char* k) { return o.t == JT_OBJ || o.t == JT_STR ? get_prop(o, internz(k)) : V_undef(); }
JsVal js_global(void) { return V_obj(G); }
JsVal js_host(int kind, int id) { JObj* o = obj_new(C_HOST, P_obj); o->hkind = kind; o->hid = id; return V_obj(o); }
int js_host_id(JsVal v, int kind) { return v.t == JT_OBJ && v.u.o->cls == C_HOST && v.u.o->hkind == kind ? v.u.o->hid : -1; }
void js_throw(const char* msg) { throw_err(P_err, msg); }
JsVal native_fn(const char* name, js_native_fn f, int nargs) {
    JObj* o = obj_new(C_NATIVE, P_fn);
    o->native = f;
    def_prop(o, K_name, V_str(internz(name)));
    def_prop(o, K_length, V_int(nargs));
    return V_obj(o);
}
JsVal js_native(const char* name, js_native_fn fn) { return native_fn(name, fn, 0); }
