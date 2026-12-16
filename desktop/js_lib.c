// js_lib.c - the built-in objects of kittix's javascript: Object, Array, String, Number, Math, JSON,
// Date, Map, Set, RegExp, errors and console. the page's own objects (document, timers) are in wm.c.
// shortcut: strings are utf-8 bytes, so length / charAt / charCodeAt count bytes, not letters.
//           fine for english pages; a page doing text work on other scripts gets byte answers.
#include "js_int.h"

#define A(i) ((i) < n ? a[(i)] : V_undef())
static JsVal V_null(void) { JsVal v; v.t = JT_NULL; v.u.n = 0; return v; }
static void M(JObj* o, const char* name, js_native_fn f, int nargs) { def_prop(o, internz(name), native_fn(name, f, nargs)); }
static JsVal ctor(const char* name, js_native_fn f, JObj* proto) {
    JsVal c = native_fn(name, f, 1);
    def_prop(c.u.o, internz("prototype"), V_obj(proto));
    def_prop(proto, internz("constructor"), c);
    def_prop(G, internz(name), c);
    return c;
}
static long long uabs(long long a) { return a < 0 ? -a : a; }
static int lower(int c) { return c >= 'A' && c <= 'Z' ? c + 32 : c; }
static int scmp(JStr* a, JStr* b) { int n = a->len < b->len ? a->len : b->len, c = memcmp(a->p, b->p, (uint32_t)n); return c ? c : a->len - b->len; }
static JsVal S(const char* s) { return V_str(internz(s)); }

// a growing text buffer
typedef struct { char* p; int n, cap; } SB;
static void sb_put(SB* b, const char* s, int n) {
    if (b->n + n > b->cap) {
        int c = b->cap ? b->cap * 2 : 64;
        while (c < b->n + n) c *= 2;
        char* q = (char*)jalloc((uint32_t)c);
        if (b->n) memcpy(q, b->p, (uint32_t)b->n);
        b->p = q; b->cap = c;
    }
    memcpy(b->p + b->n, s, (uint32_t)n); b->n += n;
}
static void sb_z(SB* b, const char* s) { sb_put(b, s, (int)strlen(s)); }
static void sb_s(SB* b, JStr* s) { sb_put(b, s->p, s->len); }
static JStr* sb_str(SB* b) { return str_new(b->p, b->n); }

// ---------------------------------------------------------------- Math
static long long PI_ = 3294199LL;                     // pi * 2^20
static long long fsqrt(long long x) {
    if (x == JNAN || x < 0) return JNAN;
    if (x == JINF) return JINF;
    int big = x >= (1LL << 43);
    unsigned long long v = big ? (unsigned long long)x : (unsigned long long)x << FB, r = 0, bit = 1ULL << 62;
    while (bit > v) bit >>= 2;
    while (bit) { if (v >= r + bit) { v -= r + bit; r = (r >> 1) + bit; } else r >>= 1; bit >>= 2; }
    return big ? (long long)(r << 10) : (long long)r;
}
static long long fsin(long long x) {
    if (n_special(x)) return JNAN;
    long long tp = 2 * PI_;
    x = n_mod(x, tp);
    if (x > PI_) x -= tp;
    if (x < -PI_) x += tp;
    if (x > PI_ / 2) x = PI_ - x;
    if (x < -PI_ / 2) x = -PI_ - x;
    long long x2 = n_mul(x, x), term = x, sum = x;
    for (int k = 1; k < 9; k++) { term = n_div(n_mul(-term, x2), (long long)((2 * k) * (2 * k + 1)) << FB); sum += term; }
    return sum;
}
static long long fcos(long long x) { return n_special(x) ? JNAN : fsin(x + PI_ / 2); }
static long long sdiv(long long a, int b) {           // a / b (b > 0): the kernel has no 64-bit division
    long long q = (long long)udiv64((unsigned long long)uabs(a), (unsigned long long)b, 0);
    return a < 0 ? -q : q;
}
static long long fatan(long long x) {
    if (x == JNAN) return JNAN;
    if (x == JINF) return PI_ / 2;
    if (x == JNINF) return -PI_ / 2;
    int neg = x < 0;
    if (neg) x = -x;
    long long add = 0;
    int inv = x > ONE;
    if (inv) x = n_div(ONE, x);
    if (x > ONE * 4 / 10) { add = PI_ / 4; x = n_div(x - ONE, x + ONE); }   // atan(x) = pi/4 + atan((x-1)/(x+1))
    long long x2 = n_mul(x, x), term = x, sum = x;
    for (int k = 1; k < 14; k++) { term = n_mul(-term, x2); sum += sdiv(term, 2 * k + 1); }
    sum += add;
    if (inv) sum = PI_ / 2 - sum;
    return neg ? -sum : sum;
}
static long long fatan2(long long y, long long x) {
    if (y == JNAN || x == JNAN) return JNAN;
    if (x == 0) return y > 0 ? PI_ / 2 : y < 0 ? -PI_ / 2 : 0;
    long long r = fatan(n_div(y, x));
    if (x < 0) r += y >= 0 ? PI_ : -PI_;
    return r;
}
static const long long LN2 = 726817LL;                // ln 2 * 2^20
static long long fexp(long long x) {
    if (x == JNAN) return JNAN;
    if (x == JINF || x > 29 * ONE) return JINF;
    if (x == JNINF || x < -15 * ONE) return 0;
    long long k = n_floor(n_div(x, LN2)) >> FB, r = x - k * LN2, term = ONE, sum = ONE;
    for (int i = 1; i < 14; i++) { term = sdiv(n_mul(term, r), i); sum += term; }
    return k >= 0 ? sum << k : sum >> -k;
}
static long long flog(long long x) {
    if (x == JNAN || x < 0) return JNAN;
    if (x == 0) return JNINF;
    if (x == JINF) return JINF;
    int k = 0;
    while (x >= 2 * ONE) { x >>= 1; k++; }
    while (x < ONE) { x <<= 1; k--; }
    long long z = n_div(x - ONE, x + ONE), z2 = n_mul(z, z), term = z, sum = z;
    for (int i = 1; i < 10; i++) { term = n_mul(term, z2); sum += sdiv(term, 2 * i + 1); }
    return 2 * sum + k * LN2;
}
static long long num(JsVal v) { return to_num(v); }
static JsVal m_abs(JsVal t, JsVal* a, int n) { (void)t; long long x = num(A(0)); return V_num(x == JNAN ? x : x == JNINF ? JINF : uabs(x)); }
static JsVal m_floor(JsVal t, JsVal* a, int n) { (void)t; return V_num(n_floor(num(A(0)))); }
static JsVal m_ceil(JsVal t, JsVal* a, int n) { (void)t; long long x = num(A(0)); return V_num(n_special(x) ? x : -n_floor(-x)); }
static JsVal m_round(JsVal t, JsVal* a, int n) { (void)t; long long x = num(A(0)); return V_num(n_special(x) ? x : n_floor(x + ONE / 2)); }
static JsVal m_trunc(JsVal t, JsVal* a, int n) { (void)t; long long x = num(A(0)); return V_num(n_special(x) ? x : x < 0 ? -n_floor(-x) : n_floor(x)); }
static JsVal m_sign(JsVal t, JsVal* a, int n) { (void)t; long long x = num(A(0)); return x == JNAN ? V_num(x) : V_int(x > 0 ? 1 : x < 0 ? -1 : 0); }
static JsVal m_minmax(JsVal* a, int n, int mx) {
    long long r = mx ? JNINF : JINF;
    for (int i = 0; i < n; i++) { long long x = num(a[i]); if (x == JNAN) return V_num(JNAN); if (mx ? x > r : x < r) r = x; }
    return V_num(r);
}
static JsVal m_min(JsVal t, JsVal* a, int n) { (void)t; return m_minmax(a, n, 0); }
static JsVal m_max(JsVal t, JsVal* a, int n) { (void)t; return m_minmax(a, n, 1); }
static JsVal m_sqrt(JsVal t, JsVal* a, int n) { (void)t; return V_num(fsqrt(num(A(0)))); }
static JsVal m_cbrt(JsVal t, JsVal* a, int n) {
    (void)t;
    long long x = num(A(0));
    if (n_special(x) || !x) return V_num(x);
    long long y = fexp(sdiv(flog(uabs(x)), 3));
    for (int i = 0; i < 4; i++) y = y - n_div(n_mul(n_mul(y, y), y) - uabs(x), 3 * n_mul(y, y));
    return V_num(x < 0 ? -y : y);
}
static JsVal m_sin(JsVal t, JsVal* a, int n) { (void)t; return V_num(fsin(num(A(0)))); }
static JsVal m_cos(JsVal t, JsVal* a, int n) { (void)t; return V_num(fcos(num(A(0)))); }
static JsVal m_tan(JsVal t, JsVal* a, int n) { (void)t; long long x = num(A(0)); return V_num(n_div(fsin(x), fcos(x))); }
static JsVal m_atan(JsVal t, JsVal* a, int n) { (void)t; return V_num(fatan(num(A(0)))); }
static JsVal m_atan2(JsVal t, JsVal* a, int n) { (void)t; return V_num(fatan2(num(A(0)), num(A(1)))); }
static JsVal m_asin(JsVal t, JsVal* a, int n) { (void)t; long long x = num(A(0)); if (x > ONE || x < -ONE) return V_num(JNAN); return V_num(fatan2(x, fsqrt(ONE - n_mul(x, x)))); }
static JsVal m_acos(JsVal t, JsVal* a, int n) { (void)t; long long x = num(A(0)); if (x > ONE || x < -ONE) return V_num(JNAN); return V_num(fatan2(fsqrt(ONE - n_mul(x, x)), x)); }
static JsVal m_exp(JsVal t, JsVal* a, int n) { (void)t; return V_num(fexp(num(A(0)))); }
static JsVal m_log(JsVal t, JsVal* a, int n) { (void)t; return V_num(flog(num(A(0)))); }
static JsVal m_log2(JsVal t, JsVal* a, int n) { (void)t; long long l = flog(num(A(0))); return V_num(n_special(l) ? l : n_div(l, LN2)); }
static JsVal m_log10(JsVal t, JsVal* a, int n) { (void)t; long long l = flog(num(A(0))); return V_num(n_special(l) ? l : n_div(l, 2414435LL)); }
JsVal math_pow(JsVal t, JsVal* a, int n) {
    (void)t;
    long long x = num(A(0)), y = num(A(1));
    if (y == 0) return V_int(1);
    if (x == JNAN || y == JNAN) return V_num(JNAN);
    if (!(y & (ONE - 1)) && !n_special(y) && uabs(y >> FB) < 100000) {   // whole power: square and multiply
        long long e = uabs(y >> FB), r = ONE, b = x;
        while (e) { if (e & 1) r = n_mul(r, b); b = n_mul(b, b); e >>= 1; }
        return V_num(y < 0 ? n_div(ONE, r) : r);
    }
    if (x < 0) return V_num(JNAN);
    if (x == 0) return V_num(y > 0 ? 0 : JINF);
    return V_num(fexp(n_mul(y, flog(x))));
}
static JsVal m_hypot(JsVal t, JsVal* a, int n) { (void)t; long long s = 0; for (int i = 0; i < n; i++) { long long x = num(a[i]); s = n_add(s, n_mul(x, x)); } return V_num(fsqrt(s)); }
static JsVal m_random(JsVal t, JsVal* a, int n) { (void)t; (void)a; (void)n; return V_num(rnd_next()); }

// ---------------------------------------------------------------- global functions
static JsVal g_parseint(JsVal t, JsVal* a, int n) {
    (void)t;
    JStr* s = to_str(A(0));
    int radix = (int)to_int(A(1)), i = 0, neg = 0, digits = 0;
    while (i < s->len && (s->p[i] == ' ' || s->p[i] == '\n' || s->p[i] == '\t' || s->p[i] == '\r')) i++;
    if (i < s->len && (s->p[i] == '-' || s->p[i] == '+')) neg = s->p[i++] == '-';
    if ((radix == 0 || radix == 16) && i + 1 < s->len && s->p[i] == '0' && (s->p[i + 1] | 32) == 'x') { radix = 16; i += 2; }
    if (!radix) radix = 10;
    if (radix < 2 || radix > 36) return V_num(JNAN);
    long long v = 0;
    for (; i < s->len; i++) {
        int c = s->p[i], d = c >= '0' && c <= '9' ? c - '0' : (c | 32) >= 'a' && (c | 32) <= 'z' ? (c | 32) - 'a' + 10 : 99;
        if (d >= radix) break;
        if (v < (1LL << 42)) v = v * radix + d;
        digits++;
    }
    if (!digits) return V_num(JNAN);
    return V_int(neg ? -v : v);
}
static JsVal g_parsefloat(JsVal t, JsVal* a, int n) {
    (void)t;
    JStr* s = to_str(A(0));
    int i = 0, used;
    while (i < s->len && (s->p[i] == ' ' || s->p[i] == '\n' || s->p[i] == '\t' || s->p[i] == '\r')) i++;
    if (i + 1 < s->len && s->p[i] == '0' && ((s->p[i + 1] | 32) == 'x' || (s->p[i + 1] | 32) == 'b' || (s->p[i + 1] | 32) == 'o')) return V_int(0);
    long long v = n_parse(s->p + i, s->len - i, &used);
    return V_num(used ? v : JNAN);
}
static JsVal g_isnan(JsVal t, JsVal* a, int n) { (void)t; return V_bool(num(A(0)) == JNAN); }
static JsVal g_isfinite(JsVal t, JsVal* a, int n) { (void)t; return V_bool(!n_special(num(A(0)))); }
static JsVal uri_enc(JsVal* a, int n, const char* keep) {
    JStr* s = to_str(A(0));
    SB b = { 0, 0, 0 };
    for (int i = 0; i < s->len; i++) {
        uint8_t c = (uint8_t)s->p[i];
        int ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9');
        for (const char* k = keep; *k && !ok; k++) ok = *k == c;
        if (ok) sb_put(&b, (const char*)&c, 1);
        else { char h[3] = { '%', "0123456789ABCDEF"[c >> 4], "0123456789ABCDEF"[c & 15] }; sb_put(&b, h, 3); }
    }
    return V_str(sb_str(&b));
}
static JsVal g_encuc(JsVal t, JsVal* a, int n) { (void)t; return uri_enc(a, n, "-_.!~*'()"); }
static JsVal g_encuri(JsVal t, JsVal* a, int n) { (void)t; return uri_enc(a, n, "-_.!~*'();/?:@&=+$,#"); }
static int hexv(int c) { return c >= '0' && c <= '9' ? c - '0' : (c | 32) >= 'a' && (c | 32) <= 'f' ? (c | 32) - 87 : -1; }
static JsVal g_decuc(JsVal t, JsVal* a, int n) {
    (void)t;
    JStr* s = to_str(A(0));
    SB b = { 0, 0, 0 };
    for (int i = 0; i < s->len; i++) {
        char c = s->p[i];
        if (c == '%' && i + 2 < s->len && hexv(s->p[i + 1]) >= 0 && hexv(s->p[i + 2]) >= 0) { c = (char)(hexv(s->p[i + 1]) * 16 + hexv(s->p[i + 2])); i += 2; }
        sb_put(&b, &c, 1);
    }
    return V_str(sb_str(&b));
}
static JsVal g_eval(JsVal t, JsVal* a, int n) {          // shortcut: runs in the global scope, not the caller's
    (void)t;
    if (A(0).t != JT_STR) return A(0);
    JsVal r;
    if (js_eval(a[0].u.s->p, a[0].u.s->len, &r)) return throw_err(P_err, js_errmsg());
    return r;
}
static JsVal g_function(JsVal t, JsVal* a, int n) {    // new Function("a", "b", "return a + b")
    (void)t;
    SB b = { 0, 0, 0 };
    sb_z(&b, "(function (");
    for (int i = 0; i < n - 1; i++) { if (i) sb_z(&b, ","); sb_s(&b, to_str(a[i])); }
    sb_z(&b, ") {\n");
    if (n) sb_s(&b, to_str(a[n - 1]));
    sb_z(&b, "\n})");
    JsVal r;
    if (js_eval(b.p, b.n, &r)) return throw_err(P_syntaxerr, js_errmsg());
    return r;
}

// ---------------------------------------------------------------- console
static void inspect(SB* b, JsVal v, int depth, int quote) {
    if (v.t == JT_STR) { if (quote) sb_z(b, "'"); sb_s(b, v.u.s); if (quote) sb_z(b, "'"); return; }
    if (v.t != JT_OBJ) { sb_s(b, to_str(v)); return; }
    JObj* o = v.u.o;
    if (is_callable(v)) { JsVal nm = get_prop(v, internz("name")); sb_z(b, "[Function"); if (nm.t == JT_STR && nm.u.s->len) { sb_z(b, ": "); sb_s(b, nm.u.s); } sb_z(b, "]"); return; }
    if (o->cls == C_ERROR || o->cls == C_DATE || o->cls == C_REGEX || o->cls == C_HOST || o->cls == C_BOX) { sb_s(b, to_str(v)); return; }
    if (depth > 2) { sb_z(b, o->cls == C_ARR ? "[Array]" : "[Object]"); return; }
    if (o->cls == C_ARR || o->cls == C_SET) {
        sb_z(b, o->cls == C_SET ? "Set(" : "[");
        for (int i = 0; i < o->len && i < 100; i++) { if (i) sb_z(b, ", "); inspect(b, o->items[i], depth + 1, 1); }
        if (o->len > 100) sb_z(b, ", ...");
        sb_z(b, o->cls == C_SET ? ")" : "]");
        return;
    }
    if (o->cls == C_MAP) {
        sb_z(b, "Map(");
        for (int i = 0; i < o->len && i < 50; i++) { if (i) sb_z(b, ", "); inspect(b, o->items[i], depth + 1, 1); sb_z(b, " => "); inspect(b, o->vals[i], depth + 1, 1); }
        sb_z(b, ")");
        return;
    }
    sb_z(b, "{");
    int k = 0;
    for (int i = 0; i < o->np && k < 50; i++) {
        if (o->props[i].k->len && o->props[i].k->p[0] == ' ') continue;
        sb_z(b, k++ ? ", " : " "); sb_s(b, o->props[i].k); sb_z(b, ": ");
        inspect(b, o->props[i].v, depth + 1, 1);
    }
    sb_z(b, k ? " }" : "}");
}
static JsVal c_log(JsVal t, JsVal* a, int n) {
    (void)t;
    SB b = { 0, 0, 0 };
    for (int i = 0; i < n; i++) { if (i) sb_z(&b, " "); inspect(&b, a[i], 0, 0); }
    js_host_log(b.p ? b.p : "", b.n);
    return V_undef();
}

// ---------------------------------------------------------------- Object
static JsVal o_keys_impl(JsVal v, int what) {          // 0 keys, 1 values, 2 entries
    JObj* r = arr_new(4);
    if (v.t == JT_STR) { for (int i = 0; i < v.u.s->len; i++) { JsVal k = V_str(key_of(V_int(i))), x = V_str(str_new(v.u.s->p + i, 1)); if (what == 2) { JObj* p = arr_new(2); arr_push(p, k); arr_push(p, x); arr_push(r, V_obj(p)); } else arr_push(r, what ? x : k); } return V_obj(r); }
    if (v.t != JT_OBJ) return V_obj(r);
    JObj* o = v.u.o;
    if (o->cls == C_ARR) for (int i = 0; i < o->len; i++) {
        JsVal k = V_str(key_of(V_int(i)));
        if (what == 2) { JObj* p = arr_new(2); arr_push(p, k); arr_push(p, o->items[i]); arr_push(r, V_obj(p)); }
        else arr_push(r, what ? o->items[i] : k);
    }
    for (int i = 0; i < o->np; i++) {
        JStr* k = o->props[i].k;
        if (k->len && k->p[0] == ' ') continue;          // hidden internal slots
        if (what == 2) { JObj* p = arr_new(2); arr_push(p, V_str(k)); arr_push(p, o->props[i].v); arr_push(r, V_obj(p)); }
        else arr_push(r, what ? o->props[i].v : V_str(k));
    }
    return V_obj(r);
}
static JsVal o_keys(JsVal t, JsVal* a, int n) { (void)t; return o_keys_impl(A(0), 0); }
static JsVal o_values(JsVal t, JsVal* a, int n) { (void)t; return o_keys_impl(A(0), 1); }
static JsVal o_entries(JsVal t, JsVal* a, int n) { (void)t; return o_keys_impl(A(0), 2); }
static JsVal o_assign(JsVal t, JsVal* a, int n) {
    (void)t;
    JsVal d = A(0);
    if (d.t != JT_OBJ) return d;
    for (int i = 1; i < n; i++) {
        if (a[i].t != JT_OBJ) continue;
        JObj* s = a[i].u.o;
        if (s->cls == C_ARR) for (int k = 0; k < s->len; k++) set_prop(d, key_of(V_int(k)), s->items[k]);
        for (int k = 0; k < s->np; k++) if (!(s->props[k].k->len && s->props[k].k->p[0] == ' ')) set_prop(d, s->props[k].k, s->props[k].v);
    }
    return d;
}
static JsVal o_create(JsVal t, JsVal* a, int n) {
    (void)t;
    JObj* o = obj_new(C_OBJ, A(0).t == JT_OBJ ? a[0].u.o : 0);
    if (A(1).t == JT_OBJ) for (int i = 0; i < a[1].u.o->np; i++) def_prop(o, a[1].u.o->props[i].k, get_prop(a[1].u.o->props[i].v, internz("value")));
    return V_obj(o);
}
static JsVal o_same(JsVal t, JsVal* a, int n) { (void)t; return A(0); }
static JsVal o_getproto(JsVal t, JsVal* a, int n) {
    (void)t;
    JsVal v = A(0);
    if (v.t == JT_STR) return V_obj(P_str);
    if (v.t == JT_NUM) return V_obj(P_num);
    if (v.t != JT_OBJ || !v.u.o->proto) return V_null();
    return V_obj(v.u.o->proto);
}
static JsVal o_setproto(JsVal t, JsVal* a, int n) { (void)t; if (A(0).t == JT_OBJ) a[0].u.o->proto = A(1).t == JT_OBJ ? a[1].u.o : 0; return A(0); }
// shortcut: a getter runs once, when defined, and its value is stored. real getters need a property kind.
static JsVal o_defprop(JsVal t, JsVal* a, int n) {
    (void)t;
    if (A(0).t != JT_OBJ) return throw_err(P_typeerr, "Object.defineProperty called on a non-object");
    JsVal d = A(2), v = get_prop(d, internz("value")), g = d.t == JT_OBJ ? get_prop(d, internz("get")) : V_undef();
    if (is_callable(g)) v = call_val(g, a[0], 0, 0);
    if (!js_pending()) set_prop(a[0], key_of(A(1)), v);
    return a[0];
}
static JsVal o_defprops(JsVal t, JsVal* a, int n) {
    (void)t;
    if (A(0).t != JT_OBJ || A(1).t != JT_OBJ) return A(0);
    for (int i = 0; i < a[1].u.o->np; i++) { JsVal args[3] = { a[0], V_str(a[1].u.o->props[i].k), a[1].u.o->props[i].v }; o_defprop(V_undef(), args, 3); }
    return a[0];
}
static JsVal o_fromentries(JsVal t, JsVal* a, int n) {
    (void)t;
    JObj* o = obj_new(C_OBJ, P_obj), *src = arr_new(4);
    if (A(0).t == JT_OBJ) spread_into(a[0], src);
    for (int i = 0; i < src->len; i++) { JsVal p = src->items[i]; set_prop(V_obj(o), key_of(get_prop(p, internz("0"))), get_prop(p, internz("1"))); }
    return V_obj(o);
}
static JsVal o_is(JsVal t, JsVal* a, int n) { (void)t; JsVal x = A(0), y = A(1); if (x.t == JT_NUM && y.t == JT_NUM && x.u.n == JNAN && y.u.n == JNAN) return V_bool(1); return V_bool(strict_eq(x, y)); }
static JsVal o_hasown(JsVal t, JsVal* a, int n) {
    JStr* k = key_of(A(0));
    if (t.t == JT_STR) return V_bool(k == internz("length") || (k->len && k->p[0] >= '0' && k->p[0] <= '9' && to_int(V_str(k)) < t.u.s->len));
    if (t.t != JT_OBJ) return V_bool(0);
    if (t.u.o->cls == C_ARR && k->len && k->p[0] >= '0' && k->p[0] <= '9') return V_bool(to_int(V_str(k)) < t.u.o->len);
    return V_bool(own_prop(t.u.o, k) != 0 || (t.u.o->cls == C_ARR && k == internz("length")));
}
static JsVal o_hasown2(JsVal t, JsVal* a, int n) { (void)t; return o_hasown(A(0), a + 1, n - 1); }
static JsVal o_tostring(JsVal t, JsVal* a, int n) {
    (void)a; (void)n;
    if (t.t == JT_OBJ && t.u.o->cls == C_ARR) return S("[object Array]");
    if (t.t == JT_NULL) return S("[object Null]");
    if (t.t == JT_UNDEF) return S("[object Undefined]");
    return S("[object Object]");
}
static JsVal o_valueof(JsVal t, JsVal* a, int n) { (void)a; (void)n; return t; }
static JsVal o_isproto(JsVal t, JsVal* a, int n) {
    if (t.t != JT_OBJ || A(0).t != JT_OBJ) return V_bool(0);
    for (JObj* p = a[0].u.o->proto; p; p = p->proto) if (p == t.u.o) return V_bool(1);
    return V_bool(0);
}
static JsVal o_ctor(JsVal t, JsVal* a, int n) { (void)t; if (A(0).t == JT_OBJ) return a[0]; return V_obj(obj_new(C_OBJ, P_obj)); }

// ---------------------------------------------------------------- Function
static JsVal f_call(JsVal t, JsVal* a, int n) { return call_val(t, A(0), n > 1 ? a + 1 : a, n > 1 ? n - 1 : 0); }
static JsVal f_apply(JsVal t, JsVal* a, int n) {
    JObj* args = arr_new(4);
    if (A(1).t == JT_OBJ) spread_into(a[1], args);
    return call_val(t, A(0), args->items, args->len);
}
static JsVal f_bind(JsVal t, JsVal* a, int n) {
    if (!is_callable(t)) return throw_err(P_typeerr, "bind needs a function");
    JObj* b = obj_new(C_BOUND, P_fn);
    b->target = t; b->bthis = A(0);
    for (int i = 1; i < n; i++) { if (b->len == b->icap) { JsVal* x = (JsVal*)jalloc((uint32_t)(b->icap + 4) * sizeof(JsVal)); if (b->len) memcpy(x, b->items, (uint32_t)b->len * sizeof(JsVal)); b->items = x; b->icap += 4; } b->items[b->len++] = a[i]; }
    return V_obj(b);
}
static JsVal f_tostring(JsVal t, JsVal* a, int n) { (void)t; (void)a; (void)n; return S("function () { [code] }"); }

// ---------------------------------------------------------------- Array
static JObj* this_arr(JsVal t) { return t.t == JT_OBJ && t.u.o->cls == C_ARR ? t.u.o : 0; }
#define ARR JObj* o = this_arr(t); if (!o) return throw_err(P_typeerr, "not an array");
static int rel(JsVal v, int len, int dflt) {           // a relative index (negative counts from the end), clamped
    if (v.t == JT_UNDEF) return dflt;
    long long i = to_int(v);
    if (i < 0) i += len;
    return i < 0 ? 0 : i > len ? len : (int)i;
}
static JsVal a_push(JsVal t, JsVal* a, int n) { ARR for (int i = 0; i < n; i++) arr_push(o, a[i]); return V_int(o->len); }
static JsVal a_pop(JsVal t, JsVal* a, int n) { (void)a; (void)n; ARR if (!o->len) return V_undef(); return o->items[--o->len]; }
static JsVal a_shift(JsVal t, JsVal* a, int n) {
    (void)a; (void)n; ARR
    if (!o->len) return V_undef();
    JsVal r = o->items[0];
    memmove(o->items, o->items + 1, (uint32_t)(o->len - 1) * sizeof(JsVal));
    o->len--;
    return r;
}
static JsVal a_unshift(JsVal t, JsVal* a, int n) {
    ARR
    int old = o->len;
    for (int i = 0; i < n; i++) arr_push(o, V_undef());
    memmove(o->items + n, o->items, (uint32_t)old * sizeof(JsVal));
    for (int i = 0; i < n; i++) o->items[i] = a[i];
    return V_int(o->len);
}
static JsVal a_slice(JsVal t, JsVal* a, int n) {
    ARR
    int s = rel(A(0), o->len, 0), e = rel(A(1), o->len, o->len);
    JObj* r = arr_new(e > s ? e - s : 0);
    for (int i = s; i < e; i++) arr_push(r, o->items[i]);
    return V_obj(r);
}
static JsVal a_splice(JsVal t, JsVal* a, int n) {
    ARR
    int s = rel(A(0), o->len, 0);
    int del = n < 2 ? o->len - s : (int)to_int(a[1]);
    if (n == 0) del = 0;
    if (del < 0) del = 0;
    if (del > o->len - s) del = o->len - s;
    JObj* r = arr_new(del);
    for (int i = 0; i < del; i++) arr_push(r, o->items[s + i]);
    int add = n > 2 ? n - 2 : 0, old = o->len, nl = old - del + add;
    if (nl > old) for (int i = old; i < nl; i++) arr_push(o, V_undef());
    memmove(o->items + s + add, o->items + s + del, (uint32_t)(old - s - del) * sizeof(JsVal));
    for (int i = 0; i < add; i++) o->items[s + i] = a[2 + i];
    o->len = nl;
    return V_obj(r);
}
static JsVal a_concat(JsVal t, JsVal* a, int n) {
    ARR
    JObj* r = arr_new(o->len + n);
    for (int i = 0; i < o->len; i++) arr_push(r, o->items[i]);
    for (int i = 0; i < n; i++) { if (a[i].t == JT_OBJ && a[i].u.o->cls == C_ARR) for (int k = 0; k < a[i].u.o->len; k++) arr_push(r, a[i].u.o->items[k]); else arr_push(r, a[i]); }
    return V_obj(r);
}
static JsVal a_join(JsVal t, JsVal* a, int n) {
    ARR
    JStr* sep = A(0).t == JT_UNDEF ? internz(",") : to_str(a[0]);
    SB b = { 0, 0, 0 };
    for (int i = 0; i < o->len; i++) {
        if (i) sb_s(&b, sep);
        if (o->items[i].t != JT_UNDEF && o->items[i].t != JT_NULL) sb_s(&b, to_str(o->items[i]));
        if (js_pending()) return V_undef();
    }
    return V_str(sb_str(&b));
}
static JsVal a_reverse(JsVal t, JsVal* a, int n) { (void)a; (void)n; ARR for (int i = 0, j = o->len - 1; i < j; i++, j--) { JsVal x = o->items[i]; o->items[i] = o->items[j]; o->items[j] = x; } return t; }
static int same0(JsVal x, JsVal y) { if (x.t == JT_NUM && y.t == JT_NUM && x.u.n == JNAN && y.u.n == JNAN) return 1; return strict_eq(x, y); }
static JsVal a_indexof(JsVal t, JsVal* a, int n) { ARR for (int i = rel(A(1), o->len, 0); i < o->len; i++) if (strict_eq(o->items[i], A(0))) return V_int(i); return V_int(-1); }
static JsVal a_lastindexof(JsVal t, JsVal* a, int n) { ARR for (int i = o->len - 1; i >= 0; i--) if (strict_eq(o->items[i], A(0))) return V_int(i); return V_int(-1); }
static JsVal a_includes(JsVal t, JsVal* a, int n) { ARR for (int i = 0; i < o->len; i++) if (same0(o->items[i], A(0))) return V_bool(1); return V_bool(0); }
// the callback functions: what = 0 forEach, 1 map, 2 filter, 3 find, 4 findIndex, 5 some, 6 every, 7 findLast, 8 findLastIndex
static JsVal a_iter(JsVal t, JsVal* a, int n, int what) {
    ARR
    JsVal f = A(0);
    if (!is_callable(f)) return throw_err(P_typeerr, "callback is not a function");
    JObj* r = what == 1 || what == 2 ? arr_new(o->len) : 0;
    int len = o->len, back = what == 7 || what == 8;
    for (int k = 0; k < len && k < o->len; k++) {
        int i = back ? len - 1 - k : k;
        JsVal x = o->items[i], args[3] = { x, V_int(i), t };
        JsVal v = call_val(f, A(1), args, 3);
        if (js_pending()) return V_undef();
        int b = to_bool(v);
        switch (what) {
        case 1: arr_push(r, v); break;
        case 2: if (b) arr_push(r, x); break;
        case 3: case 7: if (b) return x; break;
        case 4: case 8: if (b) return V_int(i); break;
        case 5: if (b) return V_bool(1); break;
        case 6: if (!b) return V_bool(0); break;
        }
    }
    switch (what) {
    case 1: case 2: return V_obj(r);
    case 4: case 8: return V_int(-1);
    case 5: return V_bool(0);
    case 6: return V_bool(1);
    }
    return V_undef();
}
static JsVal a_foreach(JsVal t, JsVal* a, int n) { return a_iter(t, a, n, 0); }
static JsVal a_map(JsVal t, JsVal* a, int n) { return a_iter(t, a, n, 1); }
static JsVal a_filter(JsVal t, JsVal* a, int n) { return a_iter(t, a, n, 2); }
static JsVal a_find(JsVal t, JsVal* a, int n) { return a_iter(t, a, n, 3); }
static JsVal a_findindex(JsVal t, JsVal* a, int n) { return a_iter(t, a, n, 4); }
static JsVal a_some(JsVal t, JsVal* a, int n) { return a_iter(t, a, n, 5); }
static JsVal a_every(JsVal t, JsVal* a, int n) { return a_iter(t, a, n, 6); }
static JsVal a_findlast(JsVal t, JsVal* a, int n) { return a_iter(t, a, n, 7); }
static JsVal a_findlastindex(JsVal t, JsVal* a, int n) { return a_iter(t, a, n, 8); }
static JsVal a_reduce_impl(JsVal t, JsVal* a, int n, int back) {
    ARR
    JsVal f = A(0);
    if (!is_callable(f)) return throw_err(P_typeerr, "callback is not a function");
    int i = back ? o->len - 1 : 0, step = back ? -1 : 1;
    JsVal acc;
    if (n > 1) acc = a[1];
    else { if (!o->len) return throw_err(P_typeerr, "reduce of an empty array with no start value"); acc = o->items[i]; i += step; }
    for (; i >= 0 && i < o->len; i += step) {
        JsVal args[4] = { acc, o->items[i], V_int(i), t };
        acc = call_val(f, V_undef(), args, 4);
        if (js_pending()) return V_undef();
    }
    return acc;
}
static JsVal a_reduce(JsVal t, JsVal* a, int n) { return a_reduce_impl(t, a, n, 0); }
static JsVal a_reduceright(JsVal t, JsVal* a, int n) { return a_reduce_impl(t, a, n, 1); }
static JsVal sort_fn;
static int sort_cmp(JsVal x, JsVal y) {
    if (x.t == JT_UNDEF) return y.t == JT_UNDEF ? 0 : 1;
    if (y.t == JT_UNDEF) return -1;
    if (is_callable(sort_fn)) {
        JsVal args[2] = { x, y };
        long long r = to_num(call_val(sort_fn, V_undef(), args, 2));
        return r < 0 ? -1 : r > 0 && r != JNAN;
    }
    return scmp(to_str(x), to_str(y));
}
static void msort(JsVal* v, JsVal* tmp, int n) {        // merge sort: stable, like browsers
    if (n < 2 || js_pending()) return;
    int h = n / 2;
    msort(v, tmp, h); msort(v + h, tmp, n - h);
    int i = 0, j = h, k = 0;
    while (i < h && j < n) tmp[k++] = sort_cmp(v[j], v[i]) < 0 ? v[j++] : v[i++];
    while (i < h) tmp[k++] = v[i++];
    while (j < n) tmp[k++] = v[j++];
    memcpy(v, tmp, (uint32_t)n * sizeof(JsVal));
}
static JsVal a_sort(JsVal t, JsVal* a, int n) {
    ARR
    JsVal save = sort_fn;
    sort_fn = A(0);
    msort(o->items, (JsVal*)jalloc((uint32_t)(o->len + 1) * sizeof(JsVal)), o->len);
    sort_fn = save;
    return t;
}
static JsVal a_fill(JsVal t, JsVal* a, int n) { ARR int s = rel(A(1), o->len, 0), e = rel(A(2), o->len, o->len); for (int i = s; i < e; i++) o->items[i] = A(0); return t; }
static void flat_into(JObj* r, JObj* o, int depth) {
    for (int i = 0; i < o->len; i++) {
        JsVal x = o->items[i];
        if (depth > 0 && x.t == JT_OBJ && x.u.o->cls == C_ARR) flat_into(r, x.u.o, depth - 1);
        else arr_push(r, x);
    }
}
static JsVal a_flat(JsVal t, JsVal* a, int n) { ARR JObj* r = arr_new(o->len); flat_into(r, o, A(0).t == JT_UNDEF ? 1 : (int)to_int(a[0])); return V_obj(r); }
static JsVal a_flatmap(JsVal t, JsVal* a, int n) { JsVal m = a_map(t, a, n); if (js_pending()) return m; JObj* r = arr_new(4); flat_into(r, m.u.o, 1); return V_obj(r); }
static JsVal a_at(JsVal t, JsVal* a, int n) { ARR long long i = to_int(A(0)); if (i < 0) i += o->len; return arr_get(o, (int)i); }
static JsVal a_keys(JsVal t, JsVal* a, int n) { (void)a; (void)n; ARR JObj* r = arr_new(o->len); for (int i = 0; i < o->len; i++) arr_push(r, V_int(i)); return V_obj(r); }
static JsVal a_values(JsVal t, JsVal* a, int n) { (void)a; (void)n; ARR JObj* r = arr_new(o->len); for (int i = 0; i < o->len; i++) arr_push(r, o->items[i]); return V_obj(r); }
static JsVal a_entries(JsVal t, JsVal* a, int n) {
    (void)a; (void)n; ARR
    JObj* r = arr_new(o->len);
    for (int i = 0; i < o->len; i++) { JObj* p = arr_new(2); arr_push(p, V_int(i)); arr_push(p, o->items[i]); arr_push(r, V_obj(p)); }
    return V_obj(r);
}
static JsVal a_tostring(JsVal t, JsVal* a, int n) { (void)a; (void)n; return a_join(t, 0, 0); }
static JsVal a_isarray(JsVal t, JsVal* a, int n) { (void)t; return V_bool(A(0).t == JT_OBJ && a[0].u.o->cls == C_ARR); }
static JsVal a_from(JsVal t, JsVal* a, int n) {
    (void)t;
    JObj* r = arr_new(4);
    JsVal src = A(0);
    if (src.t == JT_OBJ && (src.u.o->cls == C_ARR || src.u.o->cls == C_SET || src.u.o->cls == C_MAP)) spread_into(src, r);
    else if (src.t == JT_STR) spread_into(src, r);
    else if (src.t == JT_OBJ) { long long len = to_int(get_prop(src, internz("length"))); for (long long i = 0; i < len && i < 10000000; i++) arr_push(r, get_prop(src, key_of(V_int(i)))); }
    if (is_callable(A(1))) for (int i = 0; i < r->len; i++) { JsVal args[2] = { r->items[i], V_int(i) }; r->items[i] = call_val(a[1], V_undef(), args, 2); if (js_pending()) break; }
    return V_obj(r);
}
static JsVal a_of(JsVal t, JsVal* a, int n) { (void)t; JObj* r = arr_new(n); for (int i = 0; i < n; i++) arr_push(r, a[i]); return V_obj(r); }
static JsVal a_ctor(JsVal t, JsVal* a, int n) {
    (void)t;
    if (n == 1 && a[0].t == JT_NUM) {
        long long len = to_int(a[0]);
        if (len < 0 || len > 50000000) return throw_err(P_rangeerr, "invalid array length");
        JObj* r = arr_new((int)len);
        for (int i = 0; i < len; i++) arr_push(r, V_undef());
        return V_obj(r);
    }
    return a_of(t, a, n);
}

// ---------------------------------------------------------------- regular expressions
// a backtracking matcher over a small tree built from the pattern text
typedef struct RN { uint8_t t, greedy, neg; int c, min, max, grp; uint8_t* set; struct RN* next; struct RN** alts; int nalt; } RN;
enum { R_CHAR, R_ANY, R_SET, R_BOL, R_EOL, R_WB, R_NWB, R_GROUP, R_LOOK, R_BREF };
static const char *rp, *rend;
static int rgroups, rflags, rbad;
static RN* rnode(int t) { RN* n = (RN*)jalloc(sizeof(RN)); n->t = (uint8_t)t; n->min = n->max = 1; n->greedy = 1; return n; }
static void set_add(uint8_t* s, int c) { s[c >> 3] |= (uint8_t)(1 << (c & 7)); if (rflags & 2) { int o = c >= 'a' && c <= 'z' ? c - 32 : c >= 'A' && c <= 'Z' ? c + 32 : c; s[o >> 3] |= (uint8_t)(1 << (o & 7)); } }
static int is_wordc(int c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_'; }
static void set_class(uint8_t* s, int k) {           // \d \w \s
    for (int c = 0; c < 256; c++) {
        int in = k == 'd' ? c >= '0' && c <= '9' : k == 'w' ? is_wordc(c) : (c == ' ' || (c >= 9 && c <= 13) || c == 0xA0);
        if (in) s[c >> 3] |= (uint8_t)(1 << (c & 7));
    }
}
static int r_escape_char(void) {                     // after a \: the character it stands for
    char c = *rp++;
    switch (c) {
    case 'n': return '\n';
    case 't': return '\t';
    case 'r': return '\r';
    case 'f': return '\f';
    case 'v': return '\v';
    case '0': return 0;
    case 'x': if (rend - rp >= 2 && hexv(rp[0]) >= 0 && hexv(rp[1]) >= 0) { int v = hexv(rp[0]) * 16 + hexv(rp[1]); rp += 2; return v; } return 'x';
    case 'u': if (rend - rp >= 4) { int v = 0; for (int i = 0; i < 4; i++) v = v * 16 + (hexv(rp[i]) < 0 ? 0 : hexv(rp[i])); rp += 4; return v < 256 ? v : '?'; } return 'u';   // shortcut: \u above 255 matches nothing useful
    case 'c': if (rp < rend) return *rp++ & 31; return 'c';
    }
    return (uint8_t)c;
}
static void r_alts(RN* g);
static RN* r_atom(void) {
    char c = *rp++;
    RN* n;
    switch (c) {
    case '.': return rnode(R_ANY);
    case '^': return rnode(R_BOL);
    case '$': return rnode(R_EOL);
    case '(': {
        if (rend - rp >= 2 && rp[0] == '?') {
            if (rp[1] == ':') { rp += 2; n = rnode(R_GROUP); n->grp = -1; }
            else if (rp[1] == '=' || rp[1] == '!') { n = rnode(R_LOOK); n->neg = rp[1] == '!'; rp += 2; n->grp = -1; }
            else if (rp[1] == '<' && rend - rp >= 3 && rp[2] != '=' && rp[2] != '!') { while (rp < rend && *rp != '>') rp++; rp++; n = rnode(R_GROUP); n->grp = ++rgroups; }
            else { rbad = 1; return rnode(R_ANY); }
        } else { n = rnode(R_GROUP); n->grp = ++rgroups; }
        r_alts(n);
        if (rp >= rend || *rp != ')') { rbad = 1; return n; }
        rp++;
        return n;
    }
    case '[': {
        n = rnode(R_SET);
        n->set = (uint8_t*)jalloc(32);
        if (rp < rend && *rp == '^') { n->neg = 1; rp++; }
        int first = 1;
        while (rp < rend && (*rp != ']' || first)) {
            first = 0;
            int lo;
            if (*rp == '\\') {
                rp++;
                if (rp < rend && (*rp == 'd' || *rp == 'w' || *rp == 's')) { set_class(n->set, *rp++); continue; }
                if (rp < rend && (*rp == 'D' || *rp == 'W' || *rp == 'S')) { uint8_t t2[32]; memset(t2, 0, 32); set_class(t2, *rp++ | 32); for (int i = 0; i < 32; i++) n->set[i] |= (uint8_t)~t2[i]; continue; }
                if (rp < rend && *rp == 'b') { rp++; lo = '\b'; } else lo = r_escape_char();
            } else lo = (uint8_t)*rp++;
            int hi = lo;
            if (rend - rp >= 2 && *rp == '-' && rp[1] != ']') {
                rp++;
                if (*rp == '\\') { rp++; hi = r_escape_char(); } else hi = (uint8_t)*rp++;
            }
            for (int k = lo; k <= hi && k < 256; k++) set_add(n->set, k);
        }
        if (rp >= rend) rbad = 1; else rp++;
        return n;
    }
    case '\\': {
        if (rp >= rend) { rbad = 1; return rnode(R_ANY); }
        char e = *rp;
        if (e == 'd' || e == 'w' || e == 's' || e == 'D' || e == 'W' || e == 'S') {
            rp++; n = rnode(R_SET); n->set = (uint8_t*)jalloc(32);
            set_class(n->set, e | 32); n->neg = e < 'a';
            return n;
        }
        if (e == 'b') { rp++; return rnode(R_WB); }
        if (e == 'B') { rp++; return rnode(R_NWB); }
        if (e >= '1' && e <= '9') { n = rnode(R_BREF); n->c = 0; while (rp < rend && *rp >= '0' && *rp <= '9') n->c = n->c * 10 + *rp++ - '0'; return n; }
        n = rnode(R_CHAR); n->c = r_escape_char();
        return n;
    }
    }
    n = rnode(R_CHAR); n->c = (uint8_t)c;
    return n;
}
static int r_num(int* v) { if (rp >= rend || *rp < '0' || *rp > '9') return 0; *v = 0; while (rp < rend && *rp >= '0' && *rp <= '9') *v = *v * 10 + *rp++ - '0'; return 1; }
static RN* r_seq(void) {
    RN *head = 0, *tail = 0;
    while (rp < rend && *rp != '|' && *rp != ')') {
        RN* n = r_atom();
        if (rp < rend) {
            const char* save = rp;
            int q = 1;
            if (*rp == '*') { n->min = 0; n->max = 0x7FFFFFFF; rp++; }
            else if (*rp == '+') { n->min = 1; n->max = 0x7FFFFFFF; rp++; }
            else if (*rp == '?') { n->min = 0; n->max = 1; rp++; }
            else if (*rp == '{') {
                rp++;
                int lo, hi;
                if (r_num(&lo)) {
                    hi = lo;
                    if (rp < rend && *rp == ',') { rp++; if (!r_num(&hi)) hi = 0x7FFFFFFF; }
                    if (rp < rend && *rp == '}') { rp++; n->min = lo; n->max = hi; } else { rp = save; q = 0; }
                } else { rp = save; q = 0; }
            } else q = 0;
            if (!q && rp == save && *rp == '{') { RN* lit = rnode(R_CHAR); lit->c = '{'; rp++; if (tail) tail->next = n; else head = n; tail = n; n = lit; }
            else if (q && rp < rend && *rp == '?') { n->greedy = 0; rp++; }
            if (q && (n->t == R_BOL || n->t == R_EOL || n->t == R_WB || n->t == R_NWB)) rbad = 1;
        }
        if (tail) tail->next = n; else head = n;
        tail = n;
    }
    return head;
}
static void r_alts(RN* g) {
    RN* list[64];
    int k = 0;
    for (;;) {
        RN* s = r_seq();
        if (k < 64) list[k++] = s; else rbad = 1;
        if (rp < rend && *rp == '|') { rp++; continue; }
        break;
    }
    g->alts = (RN**)jalloc((uint32_t)k * sizeof(RN*));
    memcpy(g->alts, list, (uint32_t)k * sizeof(RN*));
    g->nalt = k;
}
static RN* re_compile(JObj* re) {
    if (re->fn) return (RN*)re->fn;
    JStr* src = to_str(re->target);
    rp = src->p; rend = src->p + src->len; rgroups = 0; rbad = 0; rflags = re->hid;
    RN* root = rnode(R_GROUP);
    root->grp = 0;
    r_alts(root);
    if (rp < rend || rgroups > 31) rbad = 1;
    if (rbad) { throw_err(P_syntaxerr, "invalid or unsupported regular expression"); return 0; }
    re->fn = (struct Node*)root;
    re->len = rgroups + 1;
    return root;
}

typedef struct RK { RN* g; int count, start; struct RK* up; } RK;
static const char* rs;
static int rlen, *rcap;
extern char stack_bottom[];
static int mt(RN* n, int i, RK* k);
static int r_one(RN* n, int i) {
    if (i >= rlen) return 0;
    int ch = (uint8_t)rs[i];
    switch (n->t) {
    case R_CHAR: return ch == n->c || ((rflags & 2) && lower(ch) == lower(n->c));
    case R_ANY: return (rflags & 8) || (ch != '\n' && ch != '\r');
    case R_SET: return ((n->set[ch >> 3] >> (ch & 7)) & 1) != n->neg;
    }
    return 0;
}
static int rep(RN* g, int count, int i, RK* up);
static int iter(RN* g, int count, int i, RK* up) {
    RK f = { g, count + 1, i, up };
    for (int a = 0; a < g->nalt; a++) { int r = mt(g->alts[a], i, &f); if (r >= 0) return r; }
    return -1;
}
static int grp_end(RK* k, int i) {
    RN* g = k->g;
    if (g->t == R_LOOK) return i;
    if (i == k->start && k->count > g->min && k->count > 1) return -1;   // an empty pass: stop looping
    int os = 0, oe = 0;
    if (g->grp >= 0) { os = rcap[2 * g->grp]; oe = rcap[2 * g->grp + 1]; rcap[2 * g->grp] = k->start; rcap[2 * g->grp + 1] = i; }
    int r = rep(g, k->count, i, k->up);
    if (r < 0 && g->grp >= 0) { rcap[2 * g->grp] = os; rcap[2 * g->grp + 1] = oe; }
    return r;
}
static int rep(RN* g, int count, int i, RK* up) {
    char here;
    if (&here < stack_bottom + 128 * 1024) js_fatal("RangeError: regular expression too complex");   // shortcut: deep backtracking on long text ends the script
    if (g->greedy) {
        if (count < g->max) { int r = iter(g, count, i, up); if (r >= 0) return r; }
        return count >= g->min ? mt(g->next, i, up) : -1;
    }
    if (count >= g->min) { int r = mt(g->next, i, up); if (r >= 0) return r; }
    return count < g->max ? iter(g, count, i, up) : -1;
}
extern uint32_t js_steps;
static int mt(RN* n, int i, RK* k) {
    if (++js_steps > 40000000) js_fatal("a regular expression is taking too long (stopped)");
    for (;;) {
        if (!n) return k ? grp_end(k, i) : i;
        switch (n->t) {
        case R_CHAR: case R_ANY: case R_SET: {
            if (n->min == 1 && n->max == 1) { if (!r_one(n, i)) return -1; i++; n = n->next; continue; }
            int cnt = 0;
            while (cnt < n->max && r_one(n, i + cnt)) cnt++;
            if (cnt < n->min) return -1;
            js_steps += (uint32_t)cnt;
            if (n->greedy) { for (int j = cnt; j >= n->min; j--) { int r = mt(n->next, i + j, k); if (r >= 0) return r; } }
            else for (int j = n->min; j <= cnt; j++) { int r = mt(n->next, i + j, k); if (r >= 0) return r; }
            return -1;
        }
        case R_BOL: if (i == 0 || ((rflags & 4) && rs[i - 1] == '\n')) { n = n->next; continue; } return -1;
        case R_EOL: if (i == rlen || ((rflags & 4) && rs[i] == '\n')) { n = n->next; continue; } return -1;
        case R_WB: case R_NWB: {
            int x = i > 0 && is_wordc((uint8_t)rs[i - 1]), y = i < rlen && is_wordc((uint8_t)rs[i]);
            if ((x != y) == (n->t == R_WB)) { n = n->next; continue; }
            return -1;
        }
        case R_BREF: {
            int s = n->c < 32 ? rcap[2 * n->c] : -1, e = n->c < 32 ? rcap[2 * n->c + 1] : -1;
            if (s >= 0 && e >= s) {
                if (i + e - s > rlen) return -1;
                for (int j = 0; j < e - s; j++) if (rs[i + j] != rs[s + j] && !((rflags & 2) && lower((uint8_t)rs[i + j]) == lower((uint8_t)rs[s + j]))) return -1;
                i += e - s;
            }
            n = n->next; continue;
        }
        case R_GROUP: return rep(n, 0, i, k);
        case R_LOOK: {
            int found = 0;
            RK f = { n, 1, i, 0 };
            for (int a = 0; a < n->nalt && !found; a++) found = mt(n->alts[a], i, &f) >= 0;
            if (found == !n->neg) { n = n->next; continue; }
            return -1;
        }
        }
        return -1;
    }
}
int re_match(JObj* re, const char* s, int len, int start, int* caps) {
    RN* root = re_compile(re);
    if (!root) return 0;
    rs = s; rlen = len; rcap = caps; rflags = re->hid;
    for (int p = start; p <= len; p++) {
        for (int i = 0; i < 64; i++) caps[i] = -1;
        if (mt(root, p, 0) >= 0) return 1;
        if (rflags & 16) break;                          // sticky: only at start
    }
    return 0;
}
static JObj* this_re(JsVal t) { return t.t == JT_OBJ && t.u.o->cls == C_REGEX ? t.u.o : 0; }
static JsVal re_new(JStr* src, JStr* flags) {
    JObj* r = obj_new(C_REGEX, P_regex);
    int fl = 0;
    for (int i = 0; flags && i < flags->len; i++) { char f = flags->p[i]; fl |= f == 'g' ? 1 : f == 'i' ? 2 : f == 'm' ? 4 : f == 's' ? 8 : f == 'y' ? 16 : 0; }
    r->target = V_str(src); r->hid = fl;
    def_prop(r, internz("lastIndex"), V_int(0));
    def_prop(r, internz("source"), V_str(src));
    def_prop(r, internz("global"), V_bool(fl & 1));
    if (!re_compile(r)) return V_undef();
    return V_obj(r);
}
static JsVal re_ctor(JsVal t, JsVal* a, int n) {
    (void)t;
    if (A(0).t == JT_OBJ && a[0].u.o->cls == C_REGEX) return re_new(to_str(a[0].u.o->target), A(1).t == JT_UNDEF ? 0 : to_str(a[1]));
    return re_new(A(0).t == JT_UNDEF ? internz("(?:)") : to_str(a[0]), A(1).t == JT_UNDEF ? 0 : to_str(a[1]));
}
static JsVal match_arr(JObj* re, JStr* s, int* caps) {   // the array exec() gives back
    JObj* m = arr_new(re->len);
    for (int g = 0; g < re->len; g++) arr_push(m, caps[2 * g] >= 0 ? V_str(str_new(s->p + caps[2 * g], caps[2 * g + 1] - caps[2 * g])) : V_undef());
    def_prop(m, internz("index"), V_int(caps[0]));
    def_prop(m, internz("input"), V_str(s));
    return V_obj(m);
}
static JsVal re_exec(JsVal t, JsVal* a, int n) {
    JObj* re = this_re(t);
    if (!re) return throw_err(P_typeerr, "not a regular expression");
    JStr* s = to_str(A(0));
    int caps[64], glob = re->hid & 17;
    int start = glob ? (int)to_int(get_prop(t, internz("lastIndex"))) : 0;
    if (start > s->len || !re_match(re, s->p, s->len, start, caps)) { if (glob) set_prop(t, internz("lastIndex"), V_int(0)); return V_null(); }
    if (glob) set_prop(t, internz("lastIndex"), V_int(caps[1] > caps[0] ? caps[1] : caps[1] + 1));
    return match_arr(re, s, caps);
}
static JsVal re_test(JsVal t, JsVal* a, int n) { JsVal r = re_exec(t, a, n); return V_bool(r.t == JT_OBJ); }
static JsVal re_tostring(JsVal t, JsVal* a, int n) {
    (void)a; (void)n;
    JObj* re = this_re(t);
    if (!re) return S("/(?:)/");
    SB b = { 0, 0, 0 };
    sb_z(&b, "/"); sb_s(&b, to_str(re->target)); sb_z(&b, "/");
    if (re->hid & 1) sb_z(&b, "g");
    if (re->hid & 2) sb_z(&b, "i");
    if (re->hid & 4) sb_z(&b, "m");
    return V_str(sb_str(&b));
}

// ---------------------------------------------------------------- String
static JStr* tstr(JsVal t) { return to_str(t.t == JT_OBJ && t.u.o->cls == C_BOX ? t.u.o->target : t); }
#define STR JStr* s = tstr(t); if (js_pending()) return V_undef();
static JsVal sub(JStr* s, int a, int b) { if (a < 0) a = 0; if (b > s->len) b = s->len; return V_str(b > a ? str_new(s->p + a, b - a) : internz("")); }
static int str_find(JStr* s, JStr* x, int from) {
    if (from < 0) from = 0;
    for (int i = from; i + x->len <= s->len; i++) if (!memcmp(s->p + i, x->p, (uint32_t)x->len)) return i;
    return -1;
}
static JsVal s_charat(JsVal t, JsVal* a, int n) { STR int i = (int)to_int(A(0)); return sub(s, i, i < 0 ? 0 : i + 1); }
static JsVal s_charcodeat(JsVal t, JsVal* a, int n) { STR long long i = to_int(A(0)); return i >= 0 && i < s->len ? V_int((uint8_t)s->p[i]) : V_num(JNAN); }
static JsVal s_codepointat(JsVal t, JsVal* a, int n) {
    STR long long i = to_int(A(0));
    if (i < 0 || i >= s->len) return V_undef();
    const uint8_t* p = (const uint8_t*)s->p + i;
    int left = s->len - (int)i;
    if (p[0] >= 0xF0 && left >= 4) return V_int(((p[0] & 7) << 18) | ((p[1] & 63) << 12) | ((p[2] & 63) << 6) | (p[3] & 63));
    if (p[0] >= 0xE0 && left >= 3) return V_int(((p[0] & 15) << 12) | ((p[1] & 63) << 6) | (p[2] & 63));
    if (p[0] >= 0xC0 && left >= 2) return V_int(((p[0] & 31) << 6) | (p[1] & 63));
    return V_int(p[0]);
}
static JsVal s_indexof(JsVal t, JsVal* a, int n) { STR return V_int(str_find(s, to_str(A(0)), (int)to_int(A(1)))); }
static JsVal s_lastindexof(JsVal t, JsVal* a, int n) {
    STR JStr* x = to_str(A(0));
    for (int i = s->len - x->len; i >= 0; i--) if (!memcmp(s->p + i, x->p, (uint32_t)x->len)) return V_int(i);
    return V_int(-1);
}
static JsVal s_includes(JsVal t, JsVal* a, int n) { STR return V_bool(str_find(s, to_str(A(0)), (int)to_int(A(1))) >= 0); }
static JsVal s_startswith(JsVal t, JsVal* a, int n) { STR JStr* x = to_str(A(0)); int p = (int)to_int(A(1)); return V_bool(p >= 0 && p + x->len <= s->len && !memcmp(s->p + p, x->p, (uint32_t)x->len)); }
static JsVal s_endswith(JsVal t, JsVal* a, int n) { STR JStr* x = to_str(A(0)); int e = A(1).t == JT_UNDEF ? s->len : (int)to_int(a[1]); if (e > s->len) e = s->len; return V_bool(e - x->len >= 0 && !memcmp(s->p + e - x->len, x->p, (uint32_t)x->len)); }
static JsVal s_slice(JsVal t, JsVal* a, int n) { STR return sub(s, rel(A(0), s->len, 0), rel(A(1), s->len, s->len)); }
static JsVal s_substring(JsVal t, JsVal* a, int n) {
    STR long long x = to_int(A(0)), y = A(1).t == JT_UNDEF ? s->len : to_int(a[1]);
    if (x < 0) x = 0; if (y < 0) y = 0; if (x > s->len) x = s->len; if (y > s->len) y = s->len;
    if (x > y) { long long z = x; x = y; y = z; }
    return sub(s, (int)x, (int)y);
}
static JsVal s_substr(JsVal t, JsVal* a, int n) { STR int st = rel(A(0), s->len, 0); long long l = A(1).t == JT_UNDEF ? s->len : to_int(a[1]); if (l < 0) l = 0; return sub(s, st, st + l > s->len ? s->len : st + (int)l); }
static JsVal s_case(JsVal t, int up) {
    STR char* b = (char*)jalloc((uint32_t)s->len + 1);
    for (int i = 0; i < s->len; i++) { char c = s->p[i]; b[i] = up ? (c >= 'a' && c <= 'z' ? c - 32 : c) : (char)lower((uint8_t)c); }
    return V_str(str_new(b, s->len));
}
static JsVal s_upper(JsVal t, JsVal* a, int n) { (void)a; (void)n; return s_case(t, 1); }
static JsVal s_lower(JsVal t, JsVal* a, int n) { (void)a; (void)n; return s_case(t, 0); }
static int ws(char c) { return c == ' ' || c == '\n' || c == '\t' || c == '\r' || c == '\f' || c == '\v'; }
static JsVal s_trim_impl(JsVal t, int l, int r) { STR int a = 0, b = s->len; while (l && a < b && ws(s->p[a])) a++; while (r && b > a && ws(s->p[b - 1])) b--; return sub(s, a, b); }
static JsVal s_trim(JsVal t, JsVal* a, int n) { (void)a; (void)n; return s_trim_impl(t, 1, 1); }
static JsVal s_trimstart(JsVal t, JsVal* a, int n) { (void)a; (void)n; return s_trim_impl(t, 1, 0); }
static JsVal s_trimend(JsVal t, JsVal* a, int n) { (void)a; (void)n; return s_trim_impl(t, 0, 1); }
static JsVal s_pad(JsVal t, JsVal* a, int n, int start) {
    STR long long w = to_int(A(0));
    JStr* f = A(1).t == JT_UNDEF ? internz(" ") : to_str(a[1]);
    if (w <= s->len || !f->len || w > 10000000) return V_str(s);
    SB b = { 0, 0, 0 };
    if (!start) sb_s(&b, s);
    for (int k = 0; k < w - s->len; k++) sb_put(&b, f->p + k % f->len, 1);
    if (start) sb_s(&b, s);
    return V_str(sb_str(&b));
}
static JsVal s_padstart(JsVal t, JsVal* a, int n) { return s_pad(t, a, n, 1); }
static JsVal s_padend(JsVal t, JsVal* a, int n) { return s_pad(t, a, n, 0); }
static JsVal s_repeat(JsVal t, JsVal* a, int n) {
    STR long long c = to_int(A(0));
    if (c < 0 || (long long)s->len * c > 50000000) return throw_err(P_rangeerr, "invalid repeat count");
    SB b = { 0, 0, 0 };
    for (long long i = 0; i < c; i++) sb_s(&b, s);
    return V_str(b.p ? sb_str(&b) : internz(""));
}
static JsVal s_concat(JsVal t, JsVal* a, int n) { STR for (int i = 0; i < n; i++) s = str_cat(s, to_str(a[i])); return V_str(s); }
static JsVal s_at(JsVal t, JsVal* a, int n) { STR long long i = to_int(A(0)); if (i < 0) i += s->len; return i >= 0 && i < s->len ? sub(s, (int)i, (int)i + 1) : V_undef(); }
static JsVal s_localecompare(JsVal t, JsVal* a, int n) { STR int c = scmp(s, to_str(A(0))); return V_int(c < 0 ? -1 : c > 0); }
static JsVal s_tostring(JsVal t, JsVal* a, int n) { (void)a; (void)n; STR return V_str(s); }
static JsVal s_split(JsVal t, JsVal* a, int n) {
    STR
    JObj* r = arr_new(4);
    long long lim = A(1).t == JT_UNDEF ? 0x7FFFFFFF : to_int(a[1]);
    if (A(0).t == JT_UNDEF) { arr_push(r, V_str(s)); return V_obj(r); }
    JObj* re = this_re(A(0));
    if (re) {
        int caps[64], p = 0, at = 0;
        while (at <= s->len && r->len < lim && re_match(re, s->p, s->len, at, caps)) {
            if (caps[1] == caps[0]) { if (caps[0] >= s->len) break; if (caps[0] == p) { at = caps[0] + 1; continue; } }
            arr_push(r, sub(s, p, caps[0]));
            for (int g = 1; g < re->len; g++) arr_push(r, caps[2 * g] >= 0 ? sub(s, caps[2 * g], caps[2 * g + 1]) : V_undef());
            p = caps[1];
            at = caps[1] > caps[0] ? caps[1] : caps[1] + 1;
        }
        if (r->len < lim) arr_push(r, sub(s, p, s->len));
        return V_obj(r);
    }
    JStr* sep = to_str(a[0]);
    if (!sep->len) { for (int i = 0; i < s->len && r->len < lim; i++) arr_push(r, sub(s, i, i + 1)); return V_obj(r); }
    int p = 0, f;
    while (r->len < lim && (f = str_find(s, sep, p)) >= 0) { arr_push(r, sub(s, p, f)); p = f + sep->len; }
    if (r->len < lim) arr_push(r, sub(s, p, s->len));
    return V_obj(r);
}
// $& $1 $$ $` $' in a replacement text
static void expand(SB* b, JStr* rep, JStr* s, int* caps, int ng) {
    for (int i = 0; i < rep->len; i++) {
        char c = rep->p[i];
        if (c != '$' || i + 1 >= rep->len) { sb_put(b, &c, 1); continue; }
        char d = rep->p[i + 1];
        if (d == '$') { sb_z(b, "$"); i++; }
        else if (d == '&') { sb_put(b, s->p + caps[0], caps[1] - caps[0]); i++; }
        else if (d == '`') { sb_put(b, s->p, caps[0]); i++; }
        else if (d == '\'') { sb_put(b, s->p + caps[1], s->len - caps[1]); i++; }
        else if (d >= '0' && d <= '9') {
            int g = d - '0', used = 1;
            if (i + 2 < rep->len && rep->p[i + 2] >= '0' && rep->p[i + 2] <= '9' && g * 10 + rep->p[i + 2] - '0' < ng) { g = g * 10 + rep->p[i + 2] - '0'; used = 2; }
            if (g == 0 || g >= ng) { sb_put(b, &c, 1); continue; }
            if (caps[2 * g] >= 0) sb_put(b, s->p + caps[2 * g], caps[2 * g + 1] - caps[2 * g]);
            i += used;
        } else sb_put(b, &c, 1);
    }
}
static JsVal s_replace_impl(JsVal t, JsVal* a, int n, int all) {
    STR
    JsVal pat = A(0), rep = A(1);
    int fn = is_callable(rep);
    JStr* rs2 = fn ? 0 : to_str(rep);
    JObj* re = this_re(pat);
    JStr* ps = re ? 0 : to_str(pat);
    int caps[64], ng = re ? 0 : 1, p = 0, at = 0;
    if (re && !re_compile(re)) return V_undef();
    if (re) { ng = re->len; if (re->hid & 1) all = 1; }
    SB b = { 0, 0, 0 };
    for (;;) {
        if (re) { if (at > s->len || !re_match(re, s->p, s->len, at, caps)) break; }
        else { int f = at > s->len ? -1 : str_find(s, ps, at); if (f < 0) break; caps[0] = f; caps[1] = f + ps->len; }
        sb_put(&b, s->p + p, caps[0] - p);
        if (fn) {
            JsVal args[36]; int na = 0;
            for (int g = 0; g < ng && g < 33; g++) args[na++] = caps[2 * g] >= 0 ? sub(s, caps[2 * g], caps[2 * g + 1]) : V_undef();
            args[na++] = V_int(caps[0]); args[na++] = V_str(s);
            JsVal r = call_val(rep, V_undef(), args, na);
            if (js_pending()) return V_undef();
            sb_s(&b, to_str(r));
        } else expand(&b, rs2, s, caps, ng);
        p = caps[1];
        at = caps[1] > caps[0] ? caps[1] : caps[1] + 1;
        if (caps[1] == caps[0] && caps[0] < s->len) { sb_put(&b, s->p + caps[0], 1); p = caps[0] + 1; }
        if (!all) break;
    }
    if (p < s->len) sb_put(&b, s->p + p, s->len - p);
    return V_str(b.p ? sb_str(&b) : internz(""));
}
static JsVal s_replace(JsVal t, JsVal* a, int n) { return s_replace_impl(t, a, n, 0); }
static JsVal s_replaceall(JsVal t, JsVal* a, int n) { return s_replace_impl(t, a, n, 1); }
static JsVal s_match(JsVal t, JsVal* a, int n) {
    STR
    JObj* re = this_re(A(0));
    JsVal rv = re ? A(0) : re_new(to_str(A(0)), 0);
    if (js_pending()) return V_undef();
    re = rv.u.o;
    if (!(re->hid & 1)) { JsVal x = V_str(s); return re_exec(rv, &x, 1); }
    JObj* r = arr_new(4);
    int caps[64], at = 0;
    while (at <= s->len && re_match(re, s->p, s->len, at, caps)) { arr_push(r, sub(s, caps[0], caps[1])); at = caps[1] > caps[0] ? caps[1] : caps[1] + 1; }
    return r->len ? V_obj(r) : V_null();
}
static JsVal s_matchall(JsVal t, JsVal* a, int n) {
    STR
    JObj* re = this_re(A(0));
    JsVal rv = re ? A(0) : re_new(to_str(A(0)), internz("g"));
    if (js_pending()) return V_undef();
    re = rv.u.o;
    JObj* r = arr_new(4);
    int caps[64], at = 0;
    while (at <= s->len && re_match(re, s->p, s->len, at, caps)) { arr_push(r, match_arr(re, s, caps)); at = caps[1] > caps[0] ? caps[1] : caps[1] + 1; }
    return V_obj(r);
}
static JsVal s_search(JsVal t, JsVal* a, int n) {
    STR
    JObj* re = this_re(A(0));
    JsVal rv = re ? A(0) : re_new(to_str(A(0)), 0);
    if (js_pending()) return V_undef();
    int caps[64];
    return V_int(re_match(rv.u.o, s->p, s->len, 0, caps) ? caps[0] : -1);
}
static JsVal s_fromcharcode(JsVal t, JsVal* a, int n) {
    (void)t;
    SB b = { 0, 0, 0 };
    for (int i = 0; i < n; i++) {
        uint32_t c = (uint32_t)to_int(a[i]) & 0xFFFF;
        char o[4]; int k = 0;
        if (c < 0x80) o[k++] = (char)c;
        else if (c < 0x800) { o[k++] = (char)(0xC0 | c >> 6); o[k++] = (char)(0x80 | (c & 63)); }
        else { o[k++] = (char)(0xE0 | c >> 12); o[k++] = (char)(0x80 | ((c >> 6) & 63)); o[k++] = (char)(0x80 | (c & 63)); }
        sb_put(&b, o, k);
    }
    return V_str(b.p ? sb_str(&b) : internz(""));
}
static JsVal s_ctor(JsVal t, JsVal* a, int n) {
    (void)t;
    int isnew = js_new_call;
    JsVal v = V_str(n ? to_str(a[0]) : internz(""));
    if (!isnew) return v;
    JObj* b = obj_new(C_BOX, P_str); b->target = v;
    return V_obj(b);
}

// ---------------------------------------------------------------- Number, Boolean
static long long tnum(JsVal t) { return to_num(t.t == JT_OBJ && t.u.o->cls == C_BOX ? t.u.o->target : t); }
static JsVal fixed(long long x, int d) {
    if (n_special(x)) return V_str(to_str(V_num(x)));
    if (d < 0) d = 0;
    if (d > 20) d = 20;
    int dd = d > 6 ? 6 : d;
    unsigned long long u = (unsigned long long)uabs(x), whole = u >> FB, frac = u & (ONE - 1), scale = 1;
    for (int i = 0; i < dd; i++) scale *= 10;
    unsigned long long fd = (frac * scale + (1ULL << (FB - 1))) >> FB;
    if (fd >= scale) { whole++; fd -= scale; }
    char b[64]; int k = 0;
    if (x < 0 && (whole || fd)) b[k++] = '-';
    k += n_fmt((long long)(whole << FB), b + k);
    if (d) {
        b[k++] = '.';
        char t[8];
        for (int i = dd - 1; i >= 0; i--) { t[i] = (char)('0' + (uint32_t)fd % 10); fd = (uint32_t)fd / 10; }
        for (int i = 0; i < dd; i++) b[k++] = t[i];
        for (int i = dd; i < d; i++) b[k++] = '0';
    }
    return V_str(str_new(b, k));
}
static JsVal n_tofixed(JsVal t, JsVal* a, int n) { return fixed(tnum(t), (int)to_int(A(0))); }
static JsVal n_toprecision(JsVal t, JsVal* a, int n) {
    long long x = tnum(t);
    if (A(0).t == JT_UNDEF || n_special(x)) return V_str(to_str(V_num(x)));
    int p = (int)to_int(a[0]), digits = 0;
    unsigned long long w = (unsigned long long)uabs(x) >> FB;
    while (w) { digits++; w /= 10; }
    return fixed(x, p - (digits ? digits : 1));
}
static JsVal n_tostring(JsVal t, JsVal* a, int n) {
    long long x = tnum(t);
    int radix = A(0).t == JT_UNDEF ? 10 : (int)to_int(a[0]);
    if (radix == 10 || n_special(x) || radix < 2 || radix > 36) return V_str(to_str(V_num(x)));
    unsigned long long w = (unsigned long long)uabs(x) >> FB;
    char t2[72]; int k = 0;
    do { unsigned long long r; w = udiv64(w, (unsigned long long)radix, &r); t2[k++] = "0123456789abcdefghijklmnopqrstuvwxyz"[r]; } while (w);
    char b[72]; int m = 0;
    if (x < 0) b[m++] = '-';
    while (k) b[m++] = t2[--k];
    return V_str(str_new(b, m));
}
static JsVal n_tolocale(JsVal t, JsVal* a, int n) {
    (void)a; (void)n;
    long long x = tnum(t);
    JStr* s = to_str(V_num(n_special(x) ? x : x));
    if (n_special(x)) return V_str(s);
    JStr* f = to_str(fixed(x, 3));
    int dot = 0; while (dot < f->len && f->p[dot] != '.') dot++;
    int st = f->p[0] == '-';
    SB b = { 0, 0, 0 };
    sb_put(&b, f->p, st);
    for (int i = st; i < dot; i++) { sb_put(&b, f->p + i, 1); int left = dot - i - 1; if (left && left % 3 == 0) sb_z(&b, ","); }
    int e = f->len; while (e > dot + 1 && f->p[e - 1] == '0') e--;
    if (e > dot + 1) sb_put(&b, f->p + dot, e - dot);
    return V_str(sb_str(&b));
}
static JsVal n_valueof(JsVal t, JsVal* a, int n) { (void)a; (void)n; return V_num(tnum(t)); }
static JsVal n_ctor(JsVal t, JsVal* a, int n) {
    (void)t;
    int isnew = js_new_call;
    JsVal v = V_num(n ? to_num(a[0]) : 0);
    if (!isnew) return v;
    JObj* b = obj_new(C_BOX, P_num); b->target = v;
    return V_obj(b);
}
static JsVal n_isinteger(JsVal t, JsVal* a, int n) { (void)t; return V_bool(A(0).t == JT_NUM && !n_special(a[0].u.n) && !(a[0].u.n & (ONE - 1))); }
static JsVal n_isnan2(JsVal t, JsVal* a, int n) { (void)t; return V_bool(A(0).t == JT_NUM && a[0].u.n == JNAN); }
static JsVal n_isfinite2(JsVal t, JsVal* a, int n) { (void)t; return V_bool(A(0).t == JT_NUM && !n_special(a[0].u.n)); }
static JsVal b_ctor(JsVal t, JsVal* a, int n) { (void)t; return V_bool(to_bool(A(0))); }
static JsVal b_tostring(JsVal t, JsVal* a, int n) { (void)a; (void)n; return V_str(to_str(V_bool(to_bool(t.t == JT_OBJ && t.u.o->cls == C_BOX ? t.u.o->target : t)))); }

// ---------------------------------------------------------------- errors
static JsVal mk_err(JObj* proto, JsVal th, JsVal* a, int n) {
    JObj* e = th.t == JT_OBJ && th.u.o->cls == C_ERROR ? th.u.o : obj_new(C_ERROR, proto);
    if (A(0).t != JT_UNDEF) def_prop(e, internz("message"), V_str(to_str(a[0])));
    if (A(1).t == JT_OBJ) { JsVal c = get_prop(a[1], internz("cause")); if (c.t != JT_UNDEF) def_prop(e, internz("cause"), c); }
    return V_obj(e);
}
static JsVal e_error(JsVal t, JsVal* a, int n) { return mk_err(P_err, t, a, n); }
static JsVal e_type(JsVal t, JsVal* a, int n) { return mk_err(P_typeerr, t, a, n); }
static JsVal e_range(JsVal t, JsVal* a, int n) { return mk_err(P_rangeerr, t, a, n); }
static JsVal e_syntax(JsVal t, JsVal* a, int n) { return mk_err(P_syntaxerr, t, a, n); }
static JsVal e_ref(JsVal t, JsVal* a, int n) { return mk_err(P_referr, t, a, n); }
static JsVal e_tostring(JsVal t, JsVal* a, int n) {
    (void)a; (void)n;
    JStr* nm = to_str(get_prop(t, internz("name"))), *msg = to_str(get_prop(t, internz("message")));
    if (!msg->len) return V_str(nm);
    return V_str(str_cat(str_cat(nm, internz(": ")), msg));
}

// ---------------------------------------------------------------- Date (times are utc)
static long long fdiv(long long a, long long b) { long long q = (long long)udiv64((unsigned long long)uabs(a), (unsigned long long)b, 0); if (a < 0) { q = -q; if (q * b != a) q--; } return q; }
static long long days_from_civil(long long y, int m, int d) {
    y -= m <= 2;
    long long era = fdiv(y, 400);
    int yoe = (int)(y - era * 400);
    int doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
    int doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return era * 146097 + doe - 719468;
}
typedef struct { long long y; int mo, d, h, mi, s, ms, wd; } DT;
static DT split_ms(long long ms) {
    DT t;
    long long days = fdiv(ms, 86400000);
    int rem = (int)(ms - days * 86400000);            // ints: the kernel has no 64-bit division
    t.wd = (int)(days - fdiv(days + 4, 7) * 7 + 4);   // 1970-01-01 was a thursday
    t.h = rem / 3600000; t.mi = rem / 60000 % 60; t.s = rem / 1000 % 60; t.ms = rem % 1000;
    long long z = days + 719468, era = fdiv(z, 146097);
    int doe = (int)(z - era * 146097), yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    int doy = doe - (365 * yoe + yoe / 4 - yoe / 100), mp = (5 * doy + 2) / 153;
    t.d = doy - (153 * mp + 2) / 5 + 1;
    t.mo = mp < 10 ? mp + 3 : mp - 9;
    t.y = yoe + era * 400 + (t.mo <= 2);
    return t;
}
static long long join_ms(long long y, long long mo, long long d, long long h, long long mi, long long s, long long ms) {
    y += fdiv(mo, 12); mo -= fdiv(mo, 12) * 12;
    return (days_from_civil(y, (int)mo + 1, 1) + d - 1) * 86400000 + h * 3600000 + mi * 60000 + s * 1000 + ms;
}
static JObj* this_date(JsVal t) { return t.t == JT_OBJ && t.u.o->cls == C_DATE ? t.u.o : 0; }
static long long dms(JObj* d) { return to_int(d->target); }
static const char* const wdays[] = { "Sun", "Mon", "Tue", "Wed", "Thu", "Fri", "Sat" };
static const char* const mons[] = { "Jan", "Feb", "Mar", "Apr", "May", "Jun", "Jul", "Aug", "Sep", "Oct", "Nov", "Dec" };
static void put2(SB* b, int v) { char c[2] = { (char)('0' + v / 10 % 10), (char)('0' + v % 10) }; sb_put(b, c, 2); }
static void putn(SB* b, long long v) { char t[24]; int k = n_fmt(v << FB, t); sb_put(b, t, k); }
static int date_bad(JObj* d) { return d->target.t != JT_NUM || n_special(d->target.u.n); }
JStr* date_str(JObj* d) {
    if (date_bad(d)) return internz("Invalid Date");
    DT t = split_ms(dms(d));
    SB b = { 0, 0, 0 };
    sb_z(&b, wdays[t.wd]); sb_z(&b, " "); sb_z(&b, mons[t.mo - 1]); sb_z(&b, " "); put2(&b, t.d); sb_z(&b, " "); putn(&b, t.y);
    sb_z(&b, " "); put2(&b, t.h); sb_z(&b, ":"); put2(&b, t.mi); sb_z(&b, ":"); put2(&b, t.s); sb_z(&b, " GMT+0000");
    return sb_str(&b);
}
static JsVal d_iso(JsVal t, JsVal* a, int n) {
    (void)a; (void)n;
    JObj* d = this_date(t);
    if (!d || date_bad(d)) return throw_err(P_rangeerr, "invalid time value");
    DT x = split_ms(dms(d));
    SB b = { 0, 0, 0 };
    putn(&b, x.y); sb_z(&b, "-"); put2(&b, x.mo); sb_z(&b, "-"); put2(&b, x.d); sb_z(&b, "T");
    put2(&b, x.h); sb_z(&b, ":"); put2(&b, x.mi); sb_z(&b, ":"); put2(&b, x.s); sb_z(&b, ".");
    char ms[3] = { (char)('0' + x.ms / 100), (char)('0' + x.ms / 10 % 10), (char)('0' + x.ms % 10) }; sb_put(&b, ms, 3); sb_z(&b, "Z");
    return V_str(sb_str(&b));
}
static JsVal d_str(JsVal t, JsVal* a, int n) { (void)a; (void)n; JObj* d = this_date(t); return d ? V_str(date_str(d)) : S("Invalid Date"); }
static JsVal d_datestr(JsVal t, JsVal* a, int n) {
    (void)a; (void)n;
    JObj* d = this_date(t);
    if (!d || date_bad(d)) return S("Invalid Date");
    DT x = split_ms(dms(d));
    SB b = { 0, 0, 0 };
    putn(&b, x.mo); sb_z(&b, "/"); putn(&b, x.d); sb_z(&b, "/"); putn(&b, x.y);
    return V_str(sb_str(&b));
}
static JsVal d_timestr(JsVal t, JsVal* a, int n) {
    (void)a; (void)n;
    JObj* d = this_date(t);
    if (!d || date_bad(d)) return S("Invalid Date");
    DT x = split_ms(dms(d));
    SB b = { 0, 0, 0 };
    put2(&b, x.h); sb_z(&b, ":"); put2(&b, x.mi); sb_z(&b, ":"); put2(&b, x.s);
    return V_str(sb_str(&b));
}
static JsVal d_localestr(JsVal t, JsVal* a, int n) { JsVal x = d_datestr(t, a, n), y = d_timestr(t, a, n); return V_str(str_cat(str_cat(to_str(x), internz(", ")), to_str(y))); }
static long long parse_date(JStr* s) {                // 2026-12-13, 2026-12-13T10:20:30(.123)(Z)
    int v[7] = { 0, 1, 1, 0, 0, 0, 0 }, k = 0, i = 0;
    while (i < s->len && k < 7) {
        if (s->p[i] < '0' || s->p[i] > '9') { i++; continue; }
        int x = 0, digs = 0;
        while (i < s->len && s->p[i] >= '0' && s->p[i] <= '9') { x = x * 10 + s->p[i++] - '0'; digs++; }
        if (k == 6) while (digs < 3) { x *= 10; digs++; }
        v[k++] = x;
    }
    if (k < 3 || v[1] < 1 || v[1] > 12) return JNAN;
    return join_ms(v[0], v[1] - 1, v[2], v[3], v[4], v[5], v[6]);
}
static JsVal d_ctor(JsVal t, JsVal* a, int n) {
    (void)t;
    int isnew = js_new_call;
    long long ms;
    if (!isnew) { JObj d; memset(&d, 0, sizeof d); d.target = V_int(js_host_now_ms()); return V_str(date_str(&d)); }
    if (n == 0) ms = js_host_now_ms();
    else if (n == 1 && a[0].t == JT_STR) { ms = parse_date(a[0].u.s); }
    else if (n == 1) { JObj* od = this_date(a[0]); ms = od ? dms(od) : to_int(a[0]); if (!od && to_num(a[0]) == JNAN) ms = JNAN; }
    else ms = join_ms(to_int(a[0]), to_int(A(1)), n > 2 ? to_int(a[2]) : 1, to_int(A(3)), to_int(A(4)), to_int(A(5)), to_int(A(6)));
    JObj* d = obj_new(C_DATE, P_date);
    d->target = ms == JNAN ? V_num(JNAN) : V_int(ms);
    return V_obj(d);
}
static JsVal d_now(JsVal t, JsVal* a, int n) { (void)t; (void)a; (void)n; return V_int(js_host_now_ms()); }
static JsVal d_parse(JsVal t, JsVal* a, int n) { (void)t; long long ms = parse_date(to_str(A(0))); return ms == JNAN ? V_num(JNAN) : V_int(ms); }
static JsVal d_utc(JsVal t, JsVal* a, int n) { (void)t; return V_int(join_ms(to_int(A(0)), to_int(A(1)), n > 2 ? to_int(a[2]) : 1, to_int(A(3)), to_int(A(4)), to_int(A(5)), to_int(A(6)))); }
static JsVal d_get(JsVal t, int f) {
    JObj* d = this_date(t);
    if (!d) return throw_err(P_typeerr, "not a date");
    if (date_bad(d)) return V_num(JNAN);
    long long ms = dms(d);
    if (f == 8) return V_int(ms);
    DT x = split_ms(ms);
    int v[8] = { (int)x.y, x.mo - 1, x.d, x.h, x.mi, x.s, x.ms, x.wd };
    return V_int(f == 0 ? x.y : v[f]);
}
static JsVal d_set(JsVal t, JsVal* a, int n, int f) {   // setFullYear(y, m, d), setHours(h, m, s, ms), ...
    JObj* d = this_date(t);
    if (!d) return throw_err(P_typeerr, "not a date");
    long long ms = date_bad(d) ? 0 : dms(d);
    if (f == 8) { d->target = V_int(to_int(A(0))); return d->target; }
    DT x = split_ms(ms);
    long long v[7] = { x.y, x.mo - 1, x.d, x.h, x.mi, x.s, x.ms };
    for (int i = 0; i < n && f + i < 7; i++) v[f + i] = to_int(a[i]);
    d->target = V_int(join_ms(v[0], v[1], v[2], v[3], v[4], v[5], v[6]));
    return d->target;
}
#define DG(name, f) static JsVal name(JsVal t, JsVal* a, int n) { (void)a; (void)n; return d_get(t, f); }
#define DS(name, f) static JsVal name(JsVal t, JsVal* a, int n) { return d_set(t, a, n, f); }
DG(d_year, 0) DG(d_month, 1) DG(d_date, 2) DG(d_hours, 3) DG(d_min, 4) DG(d_sec, 5) DG(d_ms, 6) DG(d_day, 7) DG(d_time, 8)
DS(d_syear, 0) DS(d_smonth, 1) DS(d_sdate, 2) DS(d_shours, 3) DS(d_smin, 4) DS(d_ssec, 5) DS(d_sms, 6) DS(d_stime, 8)
static JsVal d_tzo(JsVal t, JsVal* a, int n) { (void)t; (void)a; (void)n; return V_int(0); }

// ---------------------------------------------------------------- Map, Set
// shortcut: lookups walk the whole list; fine for the few hundred entries a page keeps
static JObj* this_coll(JsVal t, int cls) { return t.t == JT_OBJ && t.u.o->cls == cls ? t.u.o : 0; }
static int coll_find(JObj* m, JsVal k) { for (int i = 0; i < m->len; i++) if (same0(m->items[i], k)) return i; return -1; }
static void coll_put(JObj* m, JsVal k, JsVal v) {
    int i = coll_find(m, k);
    if (i >= 0) { if (m->vals) m->vals[i] = v; return; }
    if (m->len == m->icap) {
        int c = m->icap ? m->icap * 2 : 8;
        JsVal* ni = (JsVal*)jalloc((uint32_t)c * sizeof(JsVal));
        if (m->len) memcpy(ni, m->items, (uint32_t)m->len * sizeof(JsVal));
        if (m->cls == C_MAP) { JsVal* nv = (JsVal*)jalloc((uint32_t)c * sizeof(JsVal)); if (m->len) memcpy(nv, m->vals, (uint32_t)m->len * sizeof(JsVal)); m->vals = nv; }
        m->items = ni; m->icap = c;
    }
    m->items[m->len] = k;
    if (m->cls == C_MAP) m->vals[m->len] = v;
    m->len++;
}
static JsVal coll_new(int cls, JsVal* a, int n) {
    JObj* m = obj_new(cls, cls == C_MAP ? P_map : P_set);
    if (A(0).t == JT_OBJ || A(0).t == JT_STR) {
        JObj* src = arr_new(4);
        spread_into(a[0], src);
        for (int i = 0; i < src->len; i++) {
            if (cls == C_SET) coll_put(m, src->items[i], V_undef());
            else coll_put(m, get_prop(src->items[i], internz("0")), get_prop(src->items[i], internz("1")));
        }
    }
    return V_obj(m);
}
static JsVal map_ctor(JsVal t, JsVal* a, int n) { (void)t; return coll_new(C_MAP, a, n); }
static JsVal set_ctor(JsVal t, JsVal* a, int n) { (void)t; return coll_new(C_SET, a, n); }
static JObj* any_coll(JsVal t) { JObj* m = this_coll(t, C_MAP); return m ? m : this_coll(t, C_SET); }
#define COLL JObj* m = any_coll(t); if (!m) return throw_err(P_typeerr, "not a Map or Set");
static JsVal mp_get(JsVal t, JsVal* a, int n) { COLL int i = coll_find(m, A(0)); return i >= 0 && m->vals ? m->vals[i] : V_undef(); }
static JsVal mp_set(JsVal t, JsVal* a, int n) { COLL coll_put(m, A(0), A(1)); return t; }
static JsVal st_add(JsVal t, JsVal* a, int n) { COLL coll_put(m, A(0), V_undef()); return t; }
static JsVal mp_has(JsVal t, JsVal* a, int n) { COLL return V_bool(coll_find(m, A(0)) >= 0); }
static JsVal mp_delete(JsVal t, JsVal* a, int n) {
    COLL int i = coll_find(m, A(0));
    if (i < 0) return V_bool(0);
    memmove(m->items + i, m->items + i + 1, (uint32_t)(m->len - i - 1) * sizeof(JsVal));
    if (m->vals) memmove(m->vals + i, m->vals + i + 1, (uint32_t)(m->len - i - 1) * sizeof(JsVal));
    m->len--;
    return V_bool(1);
}
static JsVal mp_clear(JsVal t, JsVal* a, int n) { (void)a; (void)n; COLL m->len = 0; return V_undef(); }
static JsVal mp_foreach(JsVal t, JsVal* a, int n) {
    COLL
    if (!is_callable(A(0))) return throw_err(P_typeerr, "callback is not a function");
    for (int i = 0; i < m->len; i++) {
        JsVal args[3] = { m->vals ? m->vals[i] : m->items[i], m->items[i], t };
        call_val(a[0], A(1), args, 3);
        if (js_pending()) break;
    }
    return V_undef();
}
static JsVal mp_list(JsVal t, int what) {             // 0 keys, 1 values, 2 entries
    COLL
    JObj* r = arr_new(m->len);
    for (int i = 0; i < m->len; i++) {
        JsVal v = m->vals ? m->vals[i] : m->items[i];
        if (what == 2) { JObj* p = arr_new(2); arr_push(p, m->items[i]); arr_push(p, v); arr_push(r, V_obj(p)); }
        else arr_push(r, what ? v : m->items[i]);
    }
    return V_obj(r);
}
static JsVal mp_keys(JsVal t, JsVal* a, int n) { (void)a; (void)n; return mp_list(t, 0); }
static JsVal mp_values(JsVal t, JsVal* a, int n) { (void)a; (void)n; return mp_list(t, 1); }
static JsVal mp_entries(JsVal t, JsVal* a, int n) { (void)a; (void)n; return mp_list(t, 2); }

// ---------------------------------------------------------------- JSON
static void json_str(SB* b, JStr* s) {
    sb_z(b, "\"");
    for (int i = 0; i < s->len; i++) {
        uint8_t c = (uint8_t)s->p[i];
        if (c == '"') sb_z(b, "\\\"");
        else if (c == '\\') sb_z(b, "\\\\");
        else if (c == '\n') sb_z(b, "\\n");
        else if (c == '\r') sb_z(b, "\\r");
        else if (c == '\t') sb_z(b, "\\t");
        else if (c < 32) { char h[6] = { '\\', 'u', '0', '0', "0123456789abcdef"[c >> 4], "0123456789abcdef"[c & 15] }; sb_put(b, h, 6); }
        else sb_put(b, (const char*)&c, 1);
    }
    sb_z(b, "\"");
}
static void json_nl(SB* b, int indent, int depth) { if (!indent) return; sb_z(b, "\n"); for (int i = 0; i < indent * depth; i++) sb_z(b, " "); }
static int json_val(SB* b, JsVal v, int indent, int depth) {   // 0 = nothing written (undefined, functions)
    if (depth > 60) { throw_err(P_typeerr, "converting a circular structure to JSON"); return 1; }
    if (v.t == JT_OBJ) {
        JsVal tj = get_prop(v, internz("toJSON"));
        if (is_callable(tj)) { v = call_val(tj, v, 0, 0); if (js_pending()) return 1; }
        else if (v.u.o->cls == C_DATE) v = d_iso(v, 0, 0);
        else if (v.u.o->cls == C_BOX) v = v.u.o->target;
    }
    switch (v.t) {
    case JT_UNDEF: return 0;
    case JT_NULL: sb_z(b, "null"); return 1;
    case JT_BOOL: sb_z(b, v.u.b ? "true" : "false"); return 1;
    case JT_NUM: if (n_special(v.u.n)) sb_z(b, "null"); else sb_s(b, to_str(v)); return 1;
    case JT_STR: json_str(b, v.u.s); return 1;
    }
    if (is_callable(v)) return 0;
    JObj* o = v.u.o;
    if (o->cls == C_ARR) {
        sb_z(b, "[");
        for (int i = 0; i < o->len; i++) {
            if (i) sb_z(b, ",");
            json_nl(b, indent, depth + 1);
            if (!json_val(b, o->items[i], indent, depth + 1)) sb_z(b, "null");
            if (js_pending()) return 1;
        }
        if (o->len) json_nl(b, indent, depth);
        sb_z(b, "]");
        return 1;
    }
    sb_z(b, "{");
    int k = 0;
    for (int i = 0; i < o->np; i++) {
        JStr* key = o->props[i].k;
        JsVal x = o->props[i].v;
        if ((key->len && key->p[0] == ' ') || x.t == JT_UNDEF || is_callable(x)) continue;
        if (k++) sb_z(b, ",");
        json_nl(b, indent, depth + 1);
        json_str(b, key);
        sb_z(b, indent ? ": " : ":");
        json_val(b, x, indent, depth + 1);
        if (js_pending()) return 1;
    }
    if (k) json_nl(b, indent, depth);
    sb_z(b, "}");
    return 1;
}
JsVal json_stringify(JsVal v, int indent) {
    SB b = { 0, 0, 0 };
    if (!json_val(&b, v, indent, 0)) return V_undef();
    return V_str(sb_str(&b));
}
static JsVal j_stringify(JsVal t, JsVal* a, int n) {
    (void)t;
    int ind = 0;
    if (A(2).t == JT_NUM) ind = (int)to_int(a[2]);
    else if (A(2).t == JT_STR) ind = a[2].u.s->len;
    if (ind > 10) ind = 10;
    return json_stringify(A(0), ind < 0 ? 0 : ind);
}
static const char *jp, *je;
static void jws(void) { while (jp < je && ws(*jp)) jp++; }
static JsVal jbad(void) { return throw_err(P_syntaxerr, "bad JSON"); }
static JsVal jvalue(int depth) {
    jws();
    if (jp >= je || depth > 200) return jbad();
    char c = *jp;
    if (c == '{') {
        jp++;
        JObj* o = obj_new(C_OBJ, P_obj);
        jws();
        if (jp < je && *jp == '}') { jp++; return V_obj(o); }
        for (;;) {
            jws();
            if (jp >= je || *jp != '"') return jbad();
            JsVal k = jvalue(depth + 1);
            if (js_pending()) return V_undef();
            jws();
            if (jp >= je || *jp != ':') return jbad();
            jp++;
            JsVal v = jvalue(depth + 1);
            if (js_pending()) return V_undef();
            set_prop(V_obj(o), key_of(k), v);
            jws();
            if (jp < je && *jp == ',') { jp++; continue; }
            if (jp < je && *jp == '}') { jp++; return V_obj(o); }
            return jbad();
        }
    }
    if (c == '[') {
        jp++;
        JObj* r = arr_new(4);
        jws();
        if (jp < je && *jp == ']') { jp++; return V_obj(r); }
        for (;;) {
            JsVal v = jvalue(depth + 1);
            if (js_pending()) return V_undef();
            arr_push(r, v);
            jws();
            if (jp < je && *jp == ',') { jp++; continue; }
            if (jp < je && *jp == ']') { jp++; return V_obj(r); }
            return jbad();
        }
    }
    if (c == '"') {
        const char* st = ++jp;
        while (jp < je && *jp != '"') { if (*jp == '\\') jp++; jp++; }
        if (jp >= je) return jbad();
        JStr* s = cook(st, 0, (int)(jp - st));
        jp++;
        return V_str(s);
    }
    if (je - jp >= 4 && !memcmp(jp, "true", 4)) { jp += 4; return V_bool(1); }
    if (je - jp >= 5 && !memcmp(jp, "false", 5)) { jp += 5; return V_bool(0); }
    if (je - jp >= 4 && !memcmp(jp, "null", 4)) { jp += 4; return V_null(); }
    if (c == '-' || (c >= '0' && c <= '9')) { int used; long long v = n_parse(jp, (int)(je - jp), &used); if (!used) return jbad(); jp += used; return V_num(v); }
    return jbad();
}
static JsVal j_parse(JsVal t, JsVal* a, int n) {
    (void)t;
    JStr* s = to_str(A(0));
    jp = s->p; je = s->p + s->len;
    JsVal v = jvalue(0);
    if (js_pending()) return V_undef();
    jws();
    if (jp < je) return jbad();
    return v;
}

// ---------------------------------------------------------------- building it all
void lib_init(void) {
    JsVal g = V_obj(G);
    // Object
    M(P_obj, "hasOwnProperty", o_hasown, 1); M(P_obj, "toString", o_tostring, 0); M(P_obj, "valueOf", o_valueof, 0);
    M(P_obj, "isPrototypeOf", o_isproto, 1); M(P_obj, "toLocaleString", o_tostring, 0);
    JsVal oc = ctor("Object", o_ctor, P_obj);
    M(oc.u.o, "keys", o_keys, 1); M(oc.u.o, "values", o_values, 1); M(oc.u.o, "entries", o_entries, 1);
    M(oc.u.o, "assign", o_assign, 2); M(oc.u.o, "create", o_create, 2); M(oc.u.o, "freeze", o_same, 1); M(oc.u.o, "seal", o_same, 1);
    M(oc.u.o, "preventExtensions", o_same, 1); M(oc.u.o, "getPrototypeOf", o_getproto, 1); M(oc.u.o, "setPrototypeOf", o_setproto, 2);
    M(oc.u.o, "defineProperty", o_defprop, 3); M(oc.u.o, "defineProperties", o_defprops, 2); M(oc.u.o, "fromEntries", o_fromentries, 1);
    M(oc.u.o, "is", o_is, 2); M(oc.u.o, "hasOwn", o_hasown2, 2); M(oc.u.o, "getOwnPropertyNames", o_keys, 1);
    // Function
    M(P_fn, "call", f_call, 1); M(P_fn, "apply", f_apply, 2); M(P_fn, "bind", f_bind, 1); M(P_fn, "toString", f_tostring, 0);
    ctor("Function", g_function, P_fn);
    // Array
    P_arr = obj_new(C_OBJ, P_obj);
    JsVal ac = ctor("Array", a_ctor, P_arr);
    M(ac.u.o, "isArray", a_isarray, 1); M(ac.u.o, "from", a_from, 1); M(ac.u.o, "of", a_of, 0);
    M(P_arr, "push", a_push, 1); M(P_arr, "pop", a_pop, 0); M(P_arr, "shift", a_shift, 0); M(P_arr, "unshift", a_unshift, 1);
    M(P_arr, "slice", a_slice, 2); M(P_arr, "splice", a_splice, 2); M(P_arr, "concat", a_concat, 1); M(P_arr, "join", a_join, 1);
    M(P_arr, "reverse", a_reverse, 0); M(P_arr, "indexOf", a_indexof, 1); M(P_arr, "lastIndexOf", a_lastindexof, 1);
    M(P_arr, "includes", a_includes, 1); M(P_arr, "forEach", a_foreach, 1); M(P_arr, "map", a_map, 1); M(P_arr, "filter", a_filter, 1);
    M(P_arr, "find", a_find, 1); M(P_arr, "findIndex", a_findindex, 1); M(P_arr, "findLast", a_findlast, 1); M(P_arr, "findLastIndex", a_findlastindex, 1);
    M(P_arr, "some", a_some, 1); M(P_arr, "every", a_every, 1); M(P_arr, "reduce", a_reduce, 1); M(P_arr, "reduceRight", a_reduceright, 1);
    M(P_arr, "sort", a_sort, 1); M(P_arr, "fill", a_fill, 1); M(P_arr, "flat", a_flat, 0); M(P_arr, "flatMap", a_flatmap, 1);
    M(P_arr, "at", a_at, 1); M(P_arr, "keys", a_keys, 0); M(P_arr, "values", a_values, 0); M(P_arr, "entries", a_entries, 0);
    M(P_arr, "toString", a_tostring, 0);
    // String
    P_str = obj_new(C_OBJ, P_obj);
    JsVal sc = ctor("String", s_ctor, P_str);
    M(sc.u.o, "fromCharCode", s_fromcharcode, 1); M(sc.u.o, "fromCodePoint", s_fromcharcode, 1);
    M(P_str, "charAt", s_charat, 1); M(P_str, "charCodeAt", s_charcodeat, 1); M(P_str, "codePointAt", s_codepointat, 1);
    M(P_str, "indexOf", s_indexof, 1); M(P_str, "lastIndexOf", s_lastindexof, 1); M(P_str, "includes", s_includes, 1);
    M(P_str, "startsWith", s_startswith, 1); M(P_str, "endsWith", s_endswith, 1); M(P_str, "slice", s_slice, 2);
    M(P_str, "substring", s_substring, 2); M(P_str, "substr", s_substr, 2); M(P_str, "toUpperCase", s_upper, 0);
    M(P_str, "toLowerCase", s_lower, 0); M(P_str, "toLocaleUpperCase", s_upper, 0); M(P_str, "toLocaleLowerCase", s_lower, 0);
    M(P_str, "trim", s_trim, 0); M(P_str, "trimStart", s_trimstart, 0); M(P_str, "trimEnd", s_trimend, 0);
    M(P_str, "padStart", s_padstart, 2); M(P_str, "padEnd", s_padend, 2); M(P_str, "repeat", s_repeat, 1);
    M(P_str, "concat", s_concat, 1); M(P_str, "at", s_at, 1); M(P_str, "localeCompare", s_localecompare, 1);
    M(P_str, "split", s_split, 2); M(P_str, "replace", s_replace, 2); M(P_str, "replaceAll", s_replaceall, 2);
    M(P_str, "match", s_match, 1); M(P_str, "matchAll", s_matchall, 1); M(P_str, "search", s_search, 1);
    M(P_str, "toString", s_tostring, 0); M(P_str, "valueOf", s_tostring, 0);
    // Number, Boolean
    P_num = obj_new(C_OBJ, P_obj);
    JsVal nc = ctor("Number", n_ctor, P_num);
    M(P_num, "toFixed", n_tofixed, 1); M(P_num, "toPrecision", n_toprecision, 1); M(P_num, "toString", n_tostring, 1);
    M(P_num, "toLocaleString", n_tolocale, 0); M(P_num, "valueOf", n_valueof, 0);
    M(nc.u.o, "isInteger", n_isinteger, 1); M(nc.u.o, "isSafeInteger", n_isinteger, 1); M(nc.u.o, "isNaN", n_isnan2, 1);
    M(nc.u.o, "isFinite", n_isfinite2, 1); M(nc.u.o, "parseFloat", g_parsefloat, 1); M(nc.u.o, "parseInt", g_parseint, 2);
    def_prop(nc.u.o, internz("MAX_SAFE_INTEGER"), V_int((1LL << 42) - 1)); def_prop(nc.u.o, internz("MIN_SAFE_INTEGER"), V_int(-(1LL << 42) + 1));
    def_prop(nc.u.o, internz("MAX_VALUE"), V_num(JINF - 1)); def_prop(nc.u.o, internz("MIN_VALUE"), V_num(1));
    def_prop(nc.u.o, internz("EPSILON"), V_num(1)); def_prop(nc.u.o, internz("NaN"), V_num(JNAN));
    def_prop(nc.u.o, internz("POSITIVE_INFINITY"), V_num(JINF)); def_prop(nc.u.o, internz("NEGATIVE_INFINITY"), V_num(JNINF));
    P_bool = obj_new(C_OBJ, P_obj);
    ctor("Boolean", b_ctor, P_bool);
    M(P_bool, "toString", b_tostring, 0);
    // errors
    P_err = obj_new(C_OBJ, P_obj);
    ctor("Error", e_error, P_err);
    def_prop(P_err, internz("name"), S("Error")); def_prop(P_err, internz("message"), S(""));
    M(P_err, "toString", e_tostring, 0);
    P_typeerr = obj_new(C_OBJ, P_err); ctor("TypeError", e_type, P_typeerr); def_prop(P_typeerr, internz("name"), S("TypeError"));
    P_rangeerr = obj_new(C_OBJ, P_err); ctor("RangeError", e_range, P_rangeerr); def_prop(P_rangeerr, internz("name"), S("RangeError"));
    P_syntaxerr = obj_new(C_OBJ, P_err); ctor("SyntaxError", e_syntax, P_syntaxerr); def_prop(P_syntaxerr, internz("name"), S("SyntaxError"));
    P_referr = obj_new(C_OBJ, P_err); ctor("ReferenceError", e_ref, P_referr); def_prop(P_referr, internz("name"), S("ReferenceError"));
    // Math
    JObj* m = obj_new(C_OBJ, P_obj);
    def_prop(G, internz("Math"), V_obj(m));
    def_prop(m, internz("PI"), V_num(PI_)); def_prop(m, internz("E"), V_num(2850325LL));
    def_prop(m, internz("LN2"), V_num(LN2)); def_prop(m, internz("LN10"), V_num(2414435LL));
    def_prop(m, internz("SQRT2"), V_num(1482910LL)); def_prop(m, internz("SQRT1_2"), V_num(741455LL));
    def_prop(m, internz("LOG2E"), V_num(1512775LL)); def_prop(m, internz("LOG10E"), V_num(455395LL));
    M(m, "abs", m_abs, 1); M(m, "floor", m_floor, 1); M(m, "ceil", m_ceil, 1); M(m, "round", m_round, 1); M(m, "trunc", m_trunc, 1);
    M(m, "sign", m_sign, 1); M(m, "min", m_min, 2); M(m, "max", m_max, 2); M(m, "sqrt", m_sqrt, 1); M(m, "cbrt", m_cbrt, 1);
    M(m, "sin", m_sin, 1); M(m, "cos", m_cos, 1); M(m, "tan", m_tan, 1); M(m, "atan", m_atan, 1); M(m, "atan2", m_atan2, 2);
    M(m, "asin", m_asin, 1); M(m, "acos", m_acos, 1); M(m, "exp", m_exp, 1); M(m, "log", m_log, 1); M(m, "log2", m_log2, 1);
    M(m, "log10", m_log10, 1); M(m, "pow", math_pow, 2); M(m, "hypot", m_hypot, 2); M(m, "random", m_random, 0);
    // JSON
    JObj* j = obj_new(C_OBJ, P_obj);
    def_prop(G, internz("JSON"), V_obj(j));
    M(j, "stringify", j_stringify, 3); M(j, "parse", j_parse, 2);
    // RegExp
    P_regex = obj_new(C_OBJ, P_obj);
    ctor("RegExp", re_ctor, P_regex);
    M(P_regex, "exec", re_exec, 1); M(P_regex, "test", re_test, 1); M(P_regex, "toString", re_tostring, 0);
    // Date
    P_date = obj_new(C_OBJ, P_obj);
    JsVal dc = ctor("Date", d_ctor, P_date);
    M(dc.u.o, "now", d_now, 0); M(dc.u.o, "parse", d_parse, 1); M(dc.u.o, "UTC", d_utc, 7);
    static const struct { const char* n; js_native_fn f; } dm[] = {
        { "getFullYear", d_year }, { "getMonth", d_month }, { "getDate", d_date }, { "getHours", d_hours }, { "getMinutes", d_min },
        { "getSeconds", d_sec }, { "getMilliseconds", d_ms }, { "getDay", d_day }, { "getTime", d_time }, { "valueOf", d_time },
        { "getUTCFullYear", d_year }, { "getUTCMonth", d_month }, { "getUTCDate", d_date }, { "getUTCHours", d_hours },
        { "getUTCMinutes", d_min }, { "getUTCSeconds", d_sec }, { "getUTCMilliseconds", d_ms }, { "getUTCDay", d_day },
        { "setFullYear", d_syear }, { "setMonth", d_smonth }, { "setDate", d_sdate }, { "setHours", d_shours }, { "setMinutes", d_smin },
        { "setSeconds", d_ssec }, { "setMilliseconds", d_sms }, { "setTime", d_stime },
        { "setUTCFullYear", d_syear }, { "setUTCMonth", d_smonth }, { "setUTCDate", d_sdate }, { "setUTCHours", d_shours },
        { "setUTCMinutes", d_smin }, { "setUTCSeconds", d_ssec },
        { "toISOString", d_iso }, { "toJSON", d_iso }, { "toString", d_str }, { "toUTCString", d_str }, { "toDateString", d_datestr },
        { "toTimeString", d_timestr }, { "toLocaleDateString", d_datestr }, { "toLocaleTimeString", d_timestr },
        { "toLocaleString", d_localestr }, { "getTimezoneOffset", d_tzo }, { 0, 0 } };
    for (int i = 0; dm[i].n; i++) M(P_date, dm[i].n, dm[i].f, 0);
    // Map, Set
    P_map = obj_new(C_OBJ, P_obj);
    ctor("Map", map_ctor, P_map);
    M(P_map, "get", mp_get, 1); M(P_map, "set", mp_set, 2); M(P_map, "has", mp_has, 1); M(P_map, "delete", mp_delete, 1);
    M(P_map, "clear", mp_clear, 0); M(P_map, "forEach", mp_foreach, 1); M(P_map, "keys", mp_keys, 0); M(P_map, "values", mp_values, 0);
    M(P_map, "entries", mp_entries, 0);
    P_set = obj_new(C_OBJ, P_obj);
    ctor("Set", set_ctor, P_set);
    M(P_set, "add", st_add, 1); M(P_set, "has", mp_has, 1); M(P_set, "delete", mp_delete, 1); M(P_set, "clear", mp_clear, 0);
    M(P_set, "forEach", mp_foreach, 1); M(P_set, "keys", mp_values, 0); M(P_set, "values", mp_values, 0); M(P_set, "entries", mp_entries, 0);
    ctor("WeakMap", map_ctor, P_map); ctor("WeakSet", set_ctor, P_set);
    def_prop(G, internz("Map"), get_prop(g, internz("Map")));
    // console and the global functions
    JObj* con = obj_new(C_OBJ, P_obj);
    def_prop(G, internz("console"), V_obj(con));
    M(con, "log", c_log, 0); M(con, "error", c_log, 0); M(con, "warn", c_log, 0); M(con, "info", c_log, 0); M(con, "debug", c_log, 0);
    M(G, "parseInt", g_parseint, 2); M(G, "parseFloat", g_parsefloat, 1); M(G, "isNaN", g_isnan, 1); M(G, "isFinite", g_isfinite, 1);
    M(G, "encodeURIComponent", g_encuc, 1); M(G, "encodeURI", g_encuri, 1); M(G, "decodeURIComponent", g_decuc, 1);
    M(G, "decodeURI", g_decuc, 1); M(G, "escape", g_encuc, 1); M(G, "unescape", g_decuc, 1); M(G, "eval", g_eval, 1);
    def_prop(G, internz("NaN"), V_num(JNAN)); def_prop(G, internz("Infinity"), V_num(JINF)); def_prop(G, internz("undefined"), V_undef());
    def_prop(G, internz("globalThis"), g); def_prop(G, internz("window"), g); def_prop(G, internz("self"), g);
    def_prop(G, internz("top"), g); def_prop(G, internz("parent"), g);
}
