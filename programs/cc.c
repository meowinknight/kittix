// cc: a c compiler that runs inside kittix. `cc game.c` reads the source, compiles it in one pass
// straight to x86 machine code and writes a kittix program (an elf file) next to it: `./game` runs it.
// no assembler or linker: the bytes of each instruction are written here directly.
//
// the language: int, char, void, pointers, arrays, structs, enums, functions (recursion included),
// global, local and static variables, if / else / while / do / for / break / continue / return, every
// c operator, string and character literals, casts, sizeof, `#define NAME value` and comments.
// the kittix library (print, getkey, open_window, ...) is built in, so `#include` lines are ignored.
// enough c to compile itself: `cc cc.c -o mycc` makes a working compiler.
// shortcut: no unions, switch, floats, function pointers or macros with arguments; structs can't be
// copied or passed by value (use pointers); unsigned is treated as int (signed compares and >>).
//
// how the code works: every expression leaves its value in eax; the left side of a binary operator
// waits on the stack. lvalues leave their address in eax until a value is needed (rv()).
#include "kittix.h"

#define BASE 0x04000000                               // where kittix loads programs
#define HDR 84                                        // elf header + one program header
#define OUT_MAX 65000                                 // a kittix file holds 64 kb
enum { VOID = 0, CHAR = 1, INT = 2, STRUCT0 = 8, PTR = 256 };   // a type: base (struct n is 8 + n) + 256 per '*'
enum { T_EOF = 0, T_NUM = 128, T_STR, T_ID,
       K_INT, K_CHAR, K_VOID, K_UNSIGNED, K_LONG, K_CONST, K_STATIC, K_IF, K_ELSE, K_WHILE, K_FOR, K_DO,
       K_RETURN, K_BREAK, K_CONTINUE, K_SIZEOF, K_STRUCT, K_SWITCH, K_ENUM,
       P_EQ, P_NE, P_LE, P_GE, P_AND, P_OR, P_SHL, P_SHR, P_INC, P_DEC,
       P_ADDA, P_SUBA, P_MULA, P_DIVA, P_MODA, P_ANDA, P_ORA, P_XORA, P_SHLA, P_SHRA, P_ARROW };
static const char* const kw[] = { "int", "char", "void", "unsigned", "long", "const", "static", "if", "else", "while",
    "for", "do", "return", "break", "continue", "sizeof", "struct", "switch", "enum", 0 };

// the library every program gets, written in the language cc compiles
static const char lib[] =
    "#define KEY_LEFT 1000\n#define KEY_RIGHT 1001\n#define KEY_UP 1002\n#define KEY_DOWN 1003\n#define NULL 0\n"
    "int exit(int c) { __syscall(0, c, 0, 0); return 0; }\n"
    "int write(char* s, int n) { return __syscall(1, s, n, 0); }\n"
    "int getkey() { return __syscall(2, 0, 0, 0); }\n"
    "int pollkey() { return __syscall(3, 0, 0, 0); }\n"
    "int sleep_ms(int ms) { return __syscall(4, ms, 0, 0); }\n"
    "int ticks_ms() { return __syscall(5, 0, 0, 0); }\n"
    "int readfile(char* p, char* b, int m) { return __syscall(6, p, b, m); }\n"
    "int writefile(char* p, char* d, int n) { return __syscall(7, p, d, n); }\n"
    "int clear() { return __syscall(8, 0, 0, 0); }\n"
    "int random() { return __syscall(9, 0, 0, 0); }\n"
    "int open_window(int w, int h, char* t) { return __syscall(10, w, h, t); }\n"
    "int present(int* px) { return __syscall(11, px, 0, 0); }\n"
    "int mouse(int* x, int* y) { return __syscall(12, x, y, 0); }\n"
    "int RGB(int r, int g, int b) { return (r << 16) | (g << 8) | b; }\n"
    "int strlen(char* s) { int n = 0; while (s[n]) n++; return n; }\n"
    "int strcmp(char* a, char* b) { while (*a && *a == *b) { a++; b++; } return *a - *b; }\n"
    "int print(char* s) { return write(s, strlen(s)); }\n"
    "int print_int(int v) { char t[12]; int n = 0; int neg = v < 0; if (neg) v = -v;\n"
    "  do { t[n++] = '0' + v % 10; v = v / 10; } while (v); if (neg) t[n++] = '-';\n"
    "  while (n) { n--; write(t + n, 1); } return 0; }\n"
    "int atoi(char* s) { int v = 0; int neg = *s == '-'; if (neg) s++;\n"
    "  while (*s >= '0' && *s <= '9') v = v * 10 + *s++ - '0'; return neg ? -v : v; }\n"
    "int readline(char* b, int max) { int n = 0; int k; for (;;) { k = getkey();\n"
    "  if (k == '\\n') { write(\"\\n\", 1); break; } if (k == '\\b') { if (n) { n--; write(\"\\b\", 1); } continue; }\n"
    "  if (k >= 32 && k < 127 && n < max - 1) { b[n++] = k; write(b + n - 1, 1); } } b[n] = 0; return n; }\n"
    "int fill_rect(int* px, int w, int h, int x, int y, int rw, int rh, int color) { int r; int c;\n"
    "  if (x < 0) { rw += x; x = 0; } if (y < 0) { rh += y; y = 0; } if (x + rw > w) rw = w - x; if (y + rh > h) rh = h - y;\n"
    "  for (r = 0; r < rh; r++) for (c = 0; c < rw; c++) px[(y + r) * w + x + c] = color; return 0; }\n";

static void strcpy_(char* d, const char* s) { while ((*d++ = *s++)) { } }

#define SRC_MAX 262144                                // all the sources together
static char src[SRC_MAX];
struct source { char path[128]; const char* text; };
static struct source files[32];
static int nfiles, cur, srcn;                         // cur: the file being compiled; srcn: bytes of src used
static unsigned char code[65536], data[16000], strs[16000], out[OUT_MAX + 512];
static int cp, dp, sp, bp;                            // sizes of code, data, string literals, zeroed data
static const char* p;                                 // where the lexer is
static const char* fname;
static int line, in_lib;

static const char* text0;                             // the text being compiled
static const char *tp, *pp, *ep;                      // where this token and the one before it start, and where that one ends
static int tl, pl, el;                                // their lines
static const char* hint;                              // a name that looks like the wrong one

// path:line:column: error: ..., then the line itself with a ^ under the place
static void fail_at(const char* at, int l, const char* msg, const char* what) {
    const char* s = at;
    while (s > text0 && s[-1] != '\n') s--;
    print(in_lib ? "(library)" : fname);
    print(":"); print_int(l); print(":"); print_int(at - s + 1);
    print(": error: "); print(msg);
    if (what) { print(" '"); print(what); print("'"); }
    if (hint) { print(", did you mean '"); print(hint); print("'?"); }
    print("\n  ");
    int n = 0;
    while (s[n] && s[n] != '\n' && s[n] != '\r') n++;
    write(s, n);
    print("\n  ");
    for (; s < at; s++) print(*s == '\t' ? "\t" : " ");
    print("^\n");
    exit(1);
}
static void fail(const char* msg, const char* what) { fail_at(tp, tl, msg, what); }

// ---- macros: #define NAME the rest of the line
struct macro { char name[32]; int text; };
static struct macro macros[200];
static char mtext[8000];
static int nmac, mpos;
static const char* mstack[8];
static int mdepth;

// ---- lexer: tok is the current token; T_NUM sets tval, T_ID tid, T_STR tstr / tlen
static int tok, tval, tlen;
static char tid[32], tstr[1024];

static int esc(void) {                                // after a backslash
    char c = *p++;
    if (c == 'n') return '\n';
    if (c == 't') return '\t';
    if (c == 'r') return '\r';
    if (c == '0') return 0;
    if (c == 'b') return '\b';
    if (c == 'e') return 27;
    if (c == 'x') {
        int v = 0;
        for (;;) {
            char h = *p;
            if (h >= '0' && h <= '9') v = v * 16 + h - '0';
            else if (h >= 'a' && h <= 'f') v = v * 16 + h - 'a' + 10;
            else if (h >= 'A' && h <= 'F') v = v * 16 + h - 'A' + 10;
            else break;
            p++;
        }
        return v;
    }
    return c;
}

static int is_id(char c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_' || (c >= '0' && c <= '9'); }

static void directive(void) {                         // a # line
    tp = p; tl = line;
    p++;
    while (*p == ' ' || *p == '\t') p++;
    if (p[0] == 'd' && p[1] == 'e' && p[2] == 'f' && p[3] == 'i' && p[4] == 'n' && p[5] == 'e') {
        p += 6;
        while (*p == ' ' || *p == '\t') p++;
        if (nmac >= 200) fail("too many #defines", 0);
        struct macro* m = &macros[nmac];
        int n = 0;
        while (is_id(*p)) { if (n < 31) m->name[n++] = *p; p++; }
        m->name[n] = 0;
        if (*p == '(') fail("macros with arguments are not supported", m->name);
        m->text = mpos;
        while (*p && *p != '\n' && !(p[0] == '/' && p[1] == '/')) { if (mpos < 7990) mtext[mpos++] = *p; p++; }
        mtext[mpos++] = 0;
        nmac++;
    }
    while (*p && *p != '\n') p++;                     // #include and the rest: ignored
}

static void lex(void) {
    for (;;) {
        char c = *p;
        if (!c) { if (mdepth) { p = mstack[--mdepth]; continue; } tok = T_EOF; tp = p; tl = line; return; }
        if (c == '\n') { line++; p++; continue; }
        if (c == ' ' || c == '\t' || c == '\r') { p++; continue; }
        if (c == '#' && !mdepth) { directive(); continue; }
        if (c == '/' && p[1] == '/') { while (*p && *p != '\n') p++; continue; }
        if (c == '/' && p[1] == '*') {
            p += 2;
            while (*p && !(p[0] == '*' && p[1] == '/')) { if (*p == '\n') line++; p++; }
            if (*p) p += 2;
            continue;
        }
        break;
    }
    if (!mdepth) { tp = p; tl = line; }               // in a macro: the place it is used
    char c = *p;
    if (c >= '0' && c <= '9') {
        unsigned v = 0;
        if (c == '0' && (p[1] == 'x' || p[1] == 'X')) {
            p += 2;
            for (;;) {
                char h = *p;
                if (h >= '0' && h <= '9') v = v * 16 + h - '0';
                else if (h >= 'a' && h <= 'f') v = v * 16 + h - 'a' + 10;
                else if (h >= 'A' && h <= 'F') v = v * 16 + h - 'A' + 10;
                else break;
                p++;
            }
        } else while (*p >= '0' && *p <= '9') v = v * 10 + *p++ - '0';
        while (*p == 'u' || *p == 'U' || *p == 'l' || *p == 'L') p++;
        tok = T_NUM; tval = (int)v;
        return;
    }
    if (c == '\'') {
        p++;
        tval = *p == '\\' ? (p++, esc()) : *p++;
        if (*p++ != '\'') fail("bad character literal", 0);
        tok = T_NUM;
        return;
    }
    if (c == '"') {
        tlen = 0;
        p++;
        while (*p && *p != '"') {
            int ch = *p == '\\' ? (p++, esc()) : *p++;
            if (tlen < 1020) tstr[tlen++] = (char)ch;
        }
        if (*p) p++;
        tok = T_STR;
        return;
    }
    if (is_id(c)) {
        int n = 0;
        while (is_id(*p)) { if (n < 31) tid[n++] = *p; p++; }
        tid[n] = 0;
        for (int i = 0; kw[i]; i++) if (!strcmp(kw[i], tid)) { tok = K_INT + i; return; }
        for (int i = 0; i < nmac; i++)
            if (!strcmp(macros[i].name, tid)) {
                if (mdepth >= 8) fail("#define nested too deep", tid);
                mstack[mdepth++] = p;
                p = mtext + macros[i].text;
                lex();
                return;
            }
        tok = T_ID;
        return;
    }
    static const char* const ops[] = { "<<=", ">>=", "==", "!=", "<=", ">=", "&&", "||", "<<", ">>", "++", "--",
        "+=", "-=", "*=", "/=", "%=", "&=", "|=", "^=", "->", 0 };
    static const int opt[] = { P_SHLA, P_SHRA, P_EQ, P_NE, P_LE, P_GE, P_AND, P_OR, P_SHL, P_SHR, P_INC, P_DEC,
        P_ADDA, P_SUBA, P_MULA, P_DIVA, P_MODA, P_ANDA, P_ORA, P_XORA, P_ARROW };
    for (int i = 0; ops[i]; i++) {
        int n = strlen(ops[i]), j = 0;
        while (j < n && p[j] == ops[i][j]) j++;
        if (j == n) { p += n; tok = opt[i]; return; }
    }
    p++;
    tok = c;
}

static void next(void) {
    pp = tp; pl = tl;
    ep = mdepth ? mstack[0] : p; el = line;
    lex();
}

static void expect(int t, const char* what) {
    if (tok != t) {
        if (tl != el) fail_at(ep, el, "expected", what);   // a forgotten ; belongs to the line it is missing from
        fail("expected", what);
    }
    next();
}

// does a type name follow (for telling a cast from parentheses)? looks ahead without lexing
static int type_follows(void) {
    const char* q = p;
    while (*q == ' ' || *q == '\t' || *q == '\n' || *q == '\r') q++;
    char w[12]; int n = 0;
    while (is_id(*q) && n < 11) w[n++] = *q++;
    w[n] = 0;
    return !strcmp(w, "int") || !strcmp(w, "char") || !strcmp(w, "void") || !strcmp(w, "unsigned") ||
           !strcmp(w, "long") || !strcmp(w, "const") || !strcmp(w, "struct") || !strcmp(w, "enum");
}

// ---- symbols
struct sym { char name[32]; int kind, ty, arr, val; };   // arr: elements; val: see kind
enum { G_VAR = 1, G_FUNC = 2, L_VAR = 3, CONST = 4 };   // val: region << 24 | offset, code offset, ebp offset, value
static struct sym gs[600], ls[300];
static int ngs, nls, frame;

static struct sym* find(struct sym* t, int n, const char* name) {
    for (int i = n - 1; i >= 0; i--) if (!strcmp(t[i].name, name)) return &t[i];
    return 0;
}
static struct sym* add(struct sym* t, int* n, int max, const char* name, int kind) {
    if (*n >= max) fail("too many names", name);
    struct sym* s = &t[(*n)++];
    int i = 0;
    while (name[i] && i < 31) { s->name[i] = name[i]; i++; }
    s->name[i] = 0;
    s->kind = kind; s->ty = INT; s->arr = 0; s->val = -1;
    return s;
}

static int far(const char* a, const char* b) {        // how many letters to change, add or remove to get from a to b
    int d[33], n = strlen(b);
    for (int j = 0; j <= n; j++) d[j] = j;
    for (int i = 0; a[i]; i++) {
        int diag = d[0];
        d[0] = i + 1;
        for (int j = 1; j <= n; j++) {
            int v = diag + (a[i] != b[j - 1]);
            diag = d[j];
            if (d[j] + 1 < v) v = d[j] + 1;
            if (d[j - 1] + 1 < v) v = d[j - 1] + 1;
            d[j] = v;
        }
    }
    return d[n];
}
static int best;
static void near(const char* name, const char* other) {   // remember other if it is the closest to name so far
    int d = far(name, other);
    if (d && d < best) { best = d; hint = other; }
}
static void near_start(const char* name) { hint = 0; best = strlen(name) < 3 ? 0 : strlen(name) < 5 ? 2 : 3; }
static void unknown(const char* name, const char* at, int l) {
    near_start(name);
    for (int i = nls - 1; i >= 0; i--) near(name, ls[i].name);
    for (int i = ngs - 1; i >= 0; i--) if (gs[i].kind != G_FUNC) near(name, gs[i].name);
    fail_at(at, l, "unknown name", name);
}

// ---- code
// fixups: places holding an address known only at the end (data and strings follow the code)
enum { R_DATA = 1, R_STR = 2, R_BSS = 3 };
struct fix { int in_data, at, region, off; };
static struct fix fixes[3000];
static int nfix;
struct call { int at; struct sym* f; const char* src; int line, file; };
static struct call calls[3000];
static int ncall;

static void e1(int b) { if (cp >= (int)sizeof code) fail("program too big", 0); code[cp++] = (unsigned char)b; }
static void e4(int v) { e1(v); e1(v >> 8); e1(v >> 16); e1(v >> 24); }
static void es(const char* b, int n) { for (int i = 0; i < n; i++) e1((unsigned char)b[i]); }
static void put4(unsigned char* b, int at, int v) { b[at] = (unsigned char)v; b[at + 1] = (unsigned char)(v >> 8); b[at + 2] = (unsigned char)(v >> 16); b[at + 3] = (unsigned char)(v >> 24); }
static void fixup(int in_data, int at, int region, int off) {
    if (nfix >= 3000) fail("program too big", 0);
    struct fix* f = &fixes[nfix++];
    f->in_data = in_data; f->at = at; f->region = region; f->off = off;
}
static void addr_of(int region, int off) { e1(0xB8); fixup(0, cp, region, off); e4(0); }   // mov eax, address
static int jump(int op) {                             // a jump to patch later: 0 jmp, 0x84 je, 0x85 jne
    if (op) { e1(0x0F); e1(op); } else e1(0xE9);
    e4(0);
    return cp - 4;
}
static void patch(int at, int target) { put4(code, at, target - (at + 4)); }
static void jump_to(int op, int target) { patch(jump(op), target); }
static void test_eax(void) { es("\x85\xc0", 2); }
static int str_lit(void) {                            // the literal (and any right after it) into the string pool
    int off = sp;
    while (tok == T_STR) {
        for (int i = 0; i < tlen; i++) { if (sp >= (int)sizeof strs - 1) fail("too much text", 0); strs[sp++] = (unsigned char)tstr[i]; }
        next();
    }
    strs[sp++] = 0;
    return off;
}

// ---- expressions
static int ty, lv;                                    // the type of the value in eax; lv: eax holds its address
struct field { char name[32]; int ty, arr, off; };
struct sdef { char name[32]; int size, f0, nf; };     // a struct: its fields are flds[f0 .. f0 + nf - 1]
static struct field flds[500];
static struct sdef sts[100];
static int nflds, nsts, is_static;
static int is_struct(int t) { return t >= STRUCT0 && t < PTR; }
static int esize(int t) {
    if (t >= PTR || t == INT) return 4;
    if (is_struct(t)) return sts[t - STRUCT0].size;
    return 1;
}
static void scale(int ecx, int n) {                   // eax (or ecx) *= n: an index into elements of n bytes
    if (n == 4) { es("\xc1", 1); e1(ecx ? 0xE1 : 0xE0); e1(2); }   // shl reg, 2
    else if (n != 1) { e1(0x69); e1(ecx ? 0xC9 : 0xC0); e4(n); }    // imul reg, reg, n
}
static void rv(void) {
    if (!lv || is_struct(ty)) return;                 // a struct stays an address
    if (ty == CHAR) es("\x0f\xbe\x00", 3); else es("\x8b\x00", 2);   // movsx eax, byte [eax] / mov eax, [eax]
    lv = 0;
}
static void store(int t) { if (t == CHAR) es("\x88\x01", 2); else es("\x89\x01", 2); }   // [ecx] = al / eax
static void assign(void);
static void expr(void);
static void unary(void);

static int cexpr(int minp);
static int stars(int t);
static int base_type(void);
static int struct_type(void) {                        // after `struct`: a name, a { field list }, or both
    char name[32];
    name[0] = 0;
    if (tok == T_ID) { strcpy_(name, tid); next(); }
    if (tok != '{') {
        for (int i = 0; i < nsts; i++) if (name[0] && !strcmp(sts[i].name, name)) return STRUCT0 + i;
        fail("unknown struct", name);
    }
    next();
    if (nsts >= 100) fail("too many structs", 0);
    int k = nsts++;
    struct sdef* sd = &sts[k];
    strcpy_(sd->name, name);
    sd->f0 = nflds; sd->nf = 0; sd->size = 0;
    int off = 0;
    while (tok != '}') {
        int bt = base_type();
        for (;;) {
            int t = stars(bt);
            if (tok != T_ID) fail("expected a field name", 0);
            if (nflds >= 500) fail("too many struct fields", 0);
            struct field* f = &flds[nflds++];
            strcpy_(f->name, tid);
            next();
            int n = 0;
            if (tok == '[') { next(); n = cexpr(1); expect(']', "]"); }
            if (esize(t) > 1) off = (off + 3) & ~3;   // ints, pointers and structs on 4-byte boundaries
            f->ty = t; f->arr = n; f->off = off;
            off += n ? n * esize(t) : esize(t);
            sd->nf++;
            if (tok != ',') break;
            next();
        }
        expect(';', ";");
    }
    next();
    sd->size = (off + 3) & ~3;
    return STRUCT0 + k;
}
static void enum_list(void) {                         // after `enum`: constants become names with values
    if (tok == T_ID) next();
    if (tok != '{') return;
    next();
    int v = 0;
    while (tok != '}') {
        if (tok != T_ID) fail("expected a name", 0);
        struct sym* s = add(gs, &ngs, 600, tid, CONST);
        next();
        if (tok == '=') { next(); v = cexpr(1); }
        s->val = v++;
        if (tok != '}') expect(',', ",");
    }
    next();
}
static int base_type(void) {
    int t = INT, seen = 0;
    is_static = 0;
    for (;;) {
        if (tok == K_CONST) { next(); continue; }
        if (tok == K_STATIC) { next(); is_static = 1; continue; }
        if (tok == K_UNSIGNED || tok == K_LONG) { next(); seen = 1; continue; }
        if (tok == K_INT) { next(); t = INT; seen = 1; continue; }
        if (tok == K_CHAR) { next(); t = CHAR; seen = 1; continue; }
        if (tok == K_VOID) { next(); t = VOID; seen = 1; continue; }
        if (tok == K_STRUCT) { next(); t = struct_type(); seen = 1; continue; }
        if (tok == K_ENUM) { next(); enum_list(); t = INT; seen = 1; continue; }
        break;
    }
    if (!seen) fail("expected a type", 0);
    return t;
}
static int stars(int t) { while (tok == '*') { t += PTR; next(); while (tok == K_CONST) next(); } return t; }
static int is_type(int t) { return t == K_INT || t == K_CHAR || t == K_VOID || t == K_UNSIGNED || t == K_LONG || t == K_CONST || t == K_STATIC || t == K_STRUCT || t == K_ENUM; }

static int prec(int t) {
    if (t == '*' || t == '/' || t == '%') return 10;
    if (t == '+' || t == '-') return 9;
    if (t == P_SHL || t == P_SHR) return 8;
    if (t == '<' || t == '>' || t == P_LE || t == P_GE) return 7;
    if (t == P_EQ || t == P_NE) return 6;
    if (t == '&') return 5;
    if (t == '^') return 4;
    if (t == '|') return 3;
    if (t == P_AND) return 2;
    if (t == P_OR) return 1;
    return 0;
}

// eax = eax op ecx, with c's pointer arithmetic; sets ty
static void apply(int op, int lt, int rt) {
    int setcc = 0;
    ty = INT;
    if (op == '+' || op == '-') {
        if (lt >= PTR && rt < PTR) { scale(1, esize(lt - PTR)); ty = lt; }
        else if (rt >= PTR && lt < PTR && op == '+') { scale(0, esize(rt - PTR)); ty = rt; }
        es(op == '+' ? "\x01\xc8" : "\x29\xc8", 2);
        if (op == '-' && lt >= PTR && rt >= PTR) {   // pointer - pointer: in elements
            int n = esize(lt - PTR);
            if (n == 4) es("\xc1\xf8\x02", 3);                                        // sar eax, 2
            else if (n != 1) { e1(0xB9); e4(n); es("\x99\xf7\xf9", 3); }             // mov ecx, n; cdq; idiv ecx
        }
    }
    else if (op == '*') es("\x0f\xaf\xc1", 3);
    else if (op == '/') es("\x99\xf7\xf9", 3);                                                        // cdq; idiv ecx
    else if (op == '%') es("\x99\xf7\xf9\x89\xd0", 5);
    else if (op == P_SHL) es("\xd3\xe0", 2);
    else if (op == P_SHR) es("\xd3\xf8", 2);
    else if (op == '&') es("\x21\xc8", 2);
    else if (op == '|') es("\x09\xc8", 2);
    else if (op == '^') es("\x31\xc8", 2);
    else if (op == '<') setcc = 0x9C;
    else if (op == '>') setcc = 0x9F;
    else if (op == P_LE) setcc = 0x9E;
    else if (op == P_GE) setcc = 0x9D;
    else if (op == P_EQ) setcc = 0x94;
    else if (op == P_NE) setcc = 0x95;
    if (setcc) { es("\x39\xc8\x0f", 3); e1(setcc); es("\xc0\x0f\xb6\xc0", 4); }    // cmp; setcc al; movzx eax, al
    lv = 0;
}

static void call(const char* name) {
    const char* at = pp;
    int n = 0, l = pl;
    next();                                           // '('
    while (tok != ')') {
        assign(); rv();
        e1(0x50);                                     // push eax
        n++;
        if (tok != ')') expect(',', ",");
    }
    next();
    if (!strcmp(name, "__syscall")) {
        if (n != 4) fail("__syscall takes 4 arguments", 0);
        es("\x5a\x59\x5b\x58\xcd\x80", 6);            // pop edx, ecx, ebx, eax; int 0x80
        ty = INT; lv = 0;
        return;
    }
    struct sym* f = find(gs, ngs, name);
    if (!f) f = add(gs, &ngs, 600, name, G_FUNC);     // not written yet: it may come further down
    if (f->kind != G_FUNC) fail_at(at, l, "not a function", name);
    e1(0xE8);
    if (ncall >= 3000) fail("program too big", 0);
    calls[ncall].at = cp; calls[ncall].f = f; calls[ncall].src = at; calls[ncall].line = l; calls[ncall].file = cur; ncall++;
    e4(0);
    if (n) { es("\x81\xc4", 2); e4(4 * n); }          // add esp, 4n
    ty = f->ty; lv = 0;
}

static void incdec(int pre, int up) {                 // ++ / -- on the lvalue in eax
    int t = ty, d = t >= PTR ? esize(t - PTR) : 1;
    if (!lv) fail("++ and -- need a variable", 0);
    es("\x89\xc1", 2);                                // mov ecx, eax
    if (t == CHAR) es("\x0f\xbe\x01", 3); else es("\x8b\x01", 2);
    if (!pre) e1(0x50);
    e1(0x05); e4(up ? d : -d);                        // add eax, d
    store(t);
    if (!pre) e1(0x58);
    ty = t; lv = 0;
}

static int sizeof_type(void) {                        // after sizeof
    int paren = tok == '(';
    if (paren) next();
    int n;
    if (is_type(tok)) { int t = stars(base_type()); n = esize(t); }
    else if (tok == T_ID) {
        struct sym* s = find(ls, nls, tid);
        if (!s) s = find(gs, ngs, tid);
        if (!s) unknown(tid, tp, tl);
        n = s->kind == CONST ? 4 : s->arr ? s->arr * esize(s->ty) : esize(s->ty);
        next();
    } else { fail("sizeof needs a type or a variable", 0); n = 0; }
    if (paren) expect(')', ")");
    return n;
}

static void postfix(void) {
    for (;;) {
        if (tok == '[') {
            rv();
            if (ty < PTR) fail("[] needs an array or pointer", 0);
            int t = ty;
            e1(0x50);
            next(); expr(); rv(); expect(']', "]");
            scale(0, esize(t - PTR));
            es("\x59\x01\xc8", 3);                    // pop ecx; add eax, ecx
            ty = t - PTR; lv = 1;
        } else if (tok == '.' || tok == P_ARROW) {
            if (tok == P_ARROW) { rv(); if (ty < PTR) fail("-> needs a pointer to a struct", 0); ty -= PTR; }
            if (!is_struct(ty)) fail("not a struct", 0);
            next();
            if (tok != T_ID) fail("expected a field name", 0);
            struct sdef* sd = &sts[ty - STRUCT0];
            struct field* f = 0;
            for (int i = 0; i < sd->nf; i++) if (!strcmp(flds[sd->f0 + i].name, tid)) f = &flds[sd->f0 + i];
            if (!f) {
                near_start(tid);
                for (int i = 0; i < sd->nf; i++) near(tid, flds[sd->f0 + i].name);
                fail("no such field", tid);
            }
            next();
            if (f->off) { e1(0x05); e4(f->off); }    // add eax, offset
            if (f->arr) { ty = f->ty + PTR; lv = 0; } else { ty = f->ty; lv = 1; }
        } else if (tok == P_INC || tok == P_DEC) {
            incdec(0, tok == P_INC);
            next();
        } else return;
    }
}

static void primary(void) {
    if (tok == T_NUM) { e1(0xB8); e4(tval); ty = INT; lv = 0; next(); return; }
    if (tok == T_STR) { addr_of(R_STR, str_lit()); ty = CHAR + PTR; lv = 0; return; }
    if (tok == '(') { next(); expr(); expect(')', ")"); return; }
    if (tok != T_ID) fail("expected an expression", 0);
    char name[32];
    strcpy_(name, tid);
    next();
    const char* at = pp;
    int l = pl;
    if (tok == '(') { call(name); return; }
    struct sym* s = find(ls, nls, name);
    if (!s) s = find(gs, ngs, name);
    if (!s) unknown(name, at, l);
    if (s->kind == CONST) { e1(0xB8); e4(s->val); ty = INT; lv = 0; return; }
    if (s->kind == G_FUNC) fail_at(at, l, "functions can only be called", name);
    if (s->kind == L_VAR) { es("\x8d\x85", 2); e4(s->val); }   // lea eax, [ebp + offset]
    else addr_of(s->val >> 24, s->val & 0xFFFFFF);
    if (s->arr) { ty = s->ty + PTR; lv = 0; }         // an array stands for its first element's address
    else { ty = s->ty; lv = 1; }
}

static void unary(void) {
    int t = tok;
    if (t == '-' || t == '!' || t == '~' || t == '+') {
        next(); unary(); rv();
        if (t == '-') es("\xf7\xd8", 2);
        if (t == '~') es("\xf7\xd0", 2);
        if (t == '!') es("\x85\xc0\x0f\x94\xc0\x0f\xb6\xc0", 8);
        if (t != '+') ty = INT;
        return;
    }
    if (t == '*') {
        next(); unary(); rv();
        if (ty < PTR) fail("* needs a pointer", 0);
        ty -= PTR; lv = 1;
        return;
    }
    if (t == '&') {
        next(); unary();
        if (!lv) fail("& needs a variable", 0);
        ty += PTR; lv = 0;
        return;
    }
    if (t == P_INC || t == P_DEC) { next(); unary(); incdec(1, t == P_INC); return; }
    if (t == K_SIZEOF) { next(); e1(0xB8); e4(sizeof_type()); ty = INT; lv = 0; return; }
    if (t == '(' && type_follows()) {                 // a cast
        next();
        int ct = stars(base_type());
        expect(')', ")");
        unary(); rv();
        ty = ct;
        return;
    }
    primary();
    postfix();
}

static void binary(int minp) {
    unary();
    for (;;) {
        int op = tok, pr = prec(op);
        if (!pr || pr < minp) return;
        rv();
        next();
        if (op == P_AND || op == P_OR) {
            test_eax();
            int j = jump(op == P_AND ? 0x84 : 0x85);
            binary(pr + 1); rv();
            es("\x85\xc0\x0f\x95\xc0\x0f\xb6\xc0", 8);   // eax = (eax != 0)
            int j2 = jump(0);
            patch(j, cp);
            if (op == P_AND) es("\x31\xc0", 2); else { e1(0xB8); e4(1); }
            patch(j2, cp);
            ty = INT;
            continue;
        }
        int lt = ty;
        e1(0x50);
        binary(pr + 1); rv();
        es("\x89\xc1\x58", 3);                        // ecx = right; pop eax = left
        apply(op, lt, ty);
    }
}

static void cond(void) {
    binary(1);
    if (tok != '?') return;
    rv(); next();
    test_eax();
    int j = jump(0x84);
    assign(); rv();
    int t = ty;
    int j2 = jump(0);
    patch(j, cp);
    expect(':', ":");
    cond(); rv();
    patch(j2, cp);
    if (t >= PTR) ty = t;
}

static void assign(void) {
    cond();
    int op = tok;
    if (op == '=') {
        if (!lv) fail("can't assign to this", 0);
        int t = ty;
        if (is_struct(t)) fail("structs can't be copied (copy the fields)", 0);
        e1(0x50);                                     // the address waits on the stack
        next(); assign(); rv();
        e1(0x59);
        store(t);
        ty = t; lv = 0;
        return;
    }
    static const int cops[] = { P_ADDA, '+', P_SUBA, '-', P_MULA, '*', P_DIVA, '/', P_MODA, '%',
                                P_ANDA, '&', P_ORA, '|', P_XORA, '^', P_SHLA, P_SHL, P_SHRA, P_SHR, 0 };
    for (int i = 0; cops[i]; i += 2)
        if (op == cops[i]) {
            if (!lv) fail("can't assign to this", 0);
            int t = ty;
            e1(0x50);                                 // address
            rv();
            e1(0x50);                                 // old value
            next(); assign(); rv();
            es("\x89\xc1\x58", 3);
            apply(cops[i + 1], t, ty);
            e1(0x59);
            store(t);
            ty = t; lv = 0;
            return;
        }
}

static void expr(void) { assign(); while (tok == ',') { next(); assign(); } }

// constant expressions: array sizes and global initial values
static int cexpr(int minp);
static int cprimary(void) {
    if (tok == T_NUM) { int v = tval; next(); return v; }
    if (tok == '-') { next(); return -cprimary(); }
    if (tok == '~') { next(); return ~cprimary(); }
    if (tok == '(') { next(); int v = cexpr(1); expect(')', ")"); return v; }
    if (tok == K_SIZEOF) { next(); return sizeof_type(); }
    if (tok == T_ID) {
        struct sym* s = find(gs, ngs, tid);
        if (!s || s->kind != CONST) fail("expected a constant", tid);
        next();
        return s->val;
    }
    fail("expected a constant", 0);
    return 0;
}
static int cexpr(int minp) {
    int v = cprimary();
    for (;;) {
        int op = tok, pr = prec(op);
        if (!pr || pr < minp) return v;
        next();
        int r = cexpr(pr + 1);
        if ((op == '/' || op == '%') && !r) fail("division by zero", 0);
        if (op == '+') v += r; else if (op == '-') v -= r; else if (op == '*') v *= r; else if (op == '/') v /= r;
        else if (op == '%') v %= r; else if (op == P_SHL) v <<= r; else if (op == P_SHR) v >>= r;
        else if (op == '&') v &= r; else if (op == '|') v |= r; else if (op == '^') v ^= r;
        else if (op == '<') v = v < r; else if (op == '>') v = v > r; else if (op == P_LE) v = v <= r;
        else if (op == P_GE) v = v >= r; else if (op == P_EQ) v = v == r; else if (op == P_NE) v = v != r;
        else if (op == P_AND) v = v && r; else v = v || r;
    }
}

// ---- statements
static int brk[200], cnt[200], nbrk, ncnt, loops;
static void stmt(void);

static void gvar(struct sym* s, int t);
static void local_decl(void) {
    int bt = base_type(), st = is_static;
    if (tok == ';') { next(); return; }               // just a struct or enum
    for (;;) {
        int t = stars(bt);
        if (tok != T_ID) fail("expected a name", 0);
        struct sym* s = add(ls, &nls, 300, tid, st ? G_VAR : L_VAR);
        next();
        if (st) {                                     // static: a global only this block sees
            gvar(s, t);
            if (tok != ',') break;
            next();
            continue;
        }
        int n = 0;
        if (tok == '[') { next(); n = cexpr(1); expect(']', "]"); if (n <= 0) fail("array size must be positive", s->name); }
        frame += ((n ? n : 1) * esize(t) + 3) & ~3;
        if (frame > 8000000) fail("local variables too big", s->name);
        s->ty = t; s->arr = n; s->val = -frame;
        if (tok == '=') {
            if (n) fail("local arrays can't have initial values (make it global)", s->name);
            next();
            es("\x8d\x85", 2); e4(s->val); e1(0x50);
            assign(); rv();
            e1(0x59);
            store(t);
        }
        if (tok != ',') break;
        next();
    }
    expect(';', ";");
}

static void loop_end(int b0, int c0, int cont_to, int brk_to) {
    while (nbrk > b0) patch(brk[--nbrk], brk_to);
    while (ncnt > c0) patch(cnt[--ncnt], cont_to);
    loops--;
}

static void stmt(void) {
    int b0 = nbrk, c0 = ncnt;
    if (tok == '{') {
        next();
        int mark = nls;
        while (tok != '}') { if (tok == T_EOF) fail("missing }", 0); stmt(); }
        next();
        nls = mark;
    } else if (is_type(tok)) {
        local_decl();
    } else if (tok == K_IF) {
        next(); expect('(', "("); expr(); rv(); expect(')', ")");
        test_eax();
        int j = jump(0x84);
        stmt();
        if (tok == K_ELSE) {
            int j2 = jump(0);
            patch(j, cp);
            next(); stmt();
            patch(j2, cp);
        } else patch(j, cp);
    } else if (tok == K_WHILE) {
        next();
        int top = cp;
        expect('(', "("); expr(); rv(); expect(')', ")");
        test_eax();
        int j = jump(0x84);
        loops++;
        stmt();
        jump_to(0, top);
        patch(j, cp);
        loop_end(b0, c0, top, cp);
    } else if (tok == K_DO) {
        next();
        int top = cp;
        loops++;
        stmt();
        int at = cp;
        expect(K_WHILE, "while"); expect('(', "("); expr(); rv(); expect(')', ")"); expect(';', ";");
        test_eax();
        jump_to(0x85, top);
        loop_end(b0, c0, at, cp);
    } else if (tok == K_FOR) {
        next(); expect('(', "(");
        int mark = nls;
        if (is_type(tok)) local_decl();
        else { if (tok != ';') expr(); expect(';', ";"); }
        int top = cp, jend = -1;
        if (tok != ';') { expr(); rv(); test_eax(); jend = jump(0x84); }
        expect(';', ";");
        int jbody = jump(0);
        int inc = cp;
        if (tok != ')') expr();
        expect(')', ")");
        jump_to(0, top);
        patch(jbody, cp);
        loops++;
        stmt();
        jump_to(0, inc);
        if (jend >= 0) patch(jend, cp);
        loop_end(b0, c0, inc, cp);
        nls = mark;
    } else if (tok == K_RETURN) {
        next();
        if (tok != ';') { expr(); rv(); }
        expect(';', ";");
        es("\x89\xec\x5d\xc3", 4);                    // mov esp, ebp; pop ebp; ret
    } else if (tok == K_BREAK || tok == K_CONTINUE) {
        if (!loops) fail("break / continue outside a loop", 0);
        if (nbrk >= 200 || ncnt >= 200) fail("too many breaks", 0);
        if (tok == K_BREAK) brk[nbrk++] = jump(0); else cnt[ncnt++] = jump(0);
        next(); expect(';', ";");
    } else if (tok == K_SWITCH) {
        fail("switch is not supported (use if / else)", 0);
    } else if (tok == ';') {
        next();
    } else {
        expr();
        expect(';', ";");
    }
}

// ---- top level: functions and global variables
static void function(struct sym* f) {
    struct { char name[32]; int ty; } params[16];
    int n = 0;
    next();                                           // '('
    while (tok != ')') {
        int t = base_type();
        if (t == VOID && tok == ')' && !n) break;     // f(void)
        t = stars(t);
        if (n >= 16) fail("too many parameters", f->name);
        params[n].name[0] = 0;
        if (tok == T_ID) { strcpy_(params[n].name, tid); next(); }
        if (tok == '[') { next(); expect(']', "]"); t += PTR; }
        params[n++].ty = t;
        if (tok != ')') expect(',', ",");
    }
    next();
    if (tok == ';') { next(); return; }               // just a declaration
    if (f->val >= 0) fail("function written twice", f->name);
    if (tok != '{') fail("expected {", 0);
    f->val = cp;
    nls = 0;
    for (int i = 0; i < n; i++) {                     // arguments are pushed left to right
        struct sym* s = add(ls, &nls, 300, params[i].name, L_VAR);
        s->ty = params[i].ty; s->val = 8 + 4 * (n - 1 - i);
    }
    es("\x55\x89\xe5\x81\xec", 5);                    // push ebp; mov ebp, esp; sub esp, frame
    int fat = cp;
    e4(0);
    frame = 0;
    stmt();
    es("\x31\xc0\x89\xec\x5d\xc3", 6);                // falling off the end returns 0
    put4(code, fat, (frame + 15) & ~15);
    nls = 0;
}

static void global_init(int t, int at) {              // one initial value, stored at data[at]
    if (tok == T_STR) {
        if (t != CHAR + PTR) fail("a string needs a char* variable", 0);
        int off = str_lit();
        fixup(1, at, R_STR, off);
        return;
    }
    if (is_struct(t)) fail("struct variables can't have initial values", 0);
    int v = cexpr(1);
    if (esize(t) == 1) data[at] = (unsigned char)v; else put4(data, at, v);
}

static void gvar(struct sym* s, int t) {            // a global's size, initial value and place
    int n = 0, open = 0;
    if (tok == '[') {
        next();
        if (tok == ']') open = 1; else n = cexpr(1);
        expect(']', "]");
        if (!open && n <= 0) fail("array size must be positive", s->name);
    }
    s->ty = t;
    int es_ = esize(t);
    if (tok == '=') {
        next();
        int off = dp;
        if (n || open) {
            int k = 0;
            if (tok == T_STR && t == CHAR) {      // char s[] = "text" "more text"
                while (tok == T_STR) {
                    for (int i = 0; i < tlen; i++) { if (dp >= (int)sizeof data - 4) fail("too much data", 0); data[dp++] = (unsigned char)tstr[i]; }
                    k += tlen;
                    next();
                }
                k++; dp++;
            } else {
                expect('{', "{");
                while (tok != '}') {
                    if (dp >= (int)sizeof data - 8) fail("too much data", 0);
                    global_init(t, dp);
                    dp += es_; k++;
                    if (tok != '}') expect(',', ",");
                }
                next();
            }
            if (open) n = k;
            if (k > n) fail("too many initial values", s->name);
            dp = off + n * es_;
            if (dp >= (int)sizeof data - 4) fail("too much data", 0);
        } else {
            dp += 4;
            global_init(t, off);
        }
        dp = (dp + 3) & ~3;
        s->val = R_DATA << 24 | off;
    } else {
        if (open) fail("array needs a size", s->name);
        int size = ((n ? n : 1) * es_ + 3) & ~3;
        s->val = R_BSS << 24 | bp;
        bp += size;
        if (bp > 12000000) fail("global variables too big (12 mb at most)", s->name);
    }
    s->arr = n;
}

static void top(void) {
    int bt = base_type();
    if (tok == ';') { next(); return; }              // just a struct or enum
    for (;;) {
        int t = stars(bt);
        if (tok != T_ID) fail("expected a name", 0);
        struct sym* s = find(gs, ngs, tid);
        if (s && s->kind == G_VAR) fail("defined twice", tid);
        if (!s) s = add(gs, &ngs, 600, tid, G_VAR);
        next();
        if (tok == '(') {
            s->kind = G_FUNC; s->ty = t;
            function(s);
            return;
        }
        if (s->kind == G_FUNC) fail("already a function", s->name);
        gvar(s, t);
        if (tok != ',') break;
        next();
    }
    expect(';', ";");
}

static void compile(const char* text) {
    p = text0 = tp = text; line = tl = 1;
    next();
    while (tok != T_EOF) top();
}

static void add_file(const char* dir, const char* name) {
    if (nfiles == 32 || strlen(dir) + strlen(name) > 127) { print("cc: too many files, or a path that is too long\n"); exit(1); }
    strcpy_(files[nfiles].path, dir);
    strcpy_(files[nfiles].path + strlen(dir), name);
    nfiles++;
}
static char* load(const char* path) {                 // a file, put after the others in src
    char* at = src + srcn;
    int n = readfile(path, at, SRC_MAX - srcn - 1);
    if (n < 0) { print("cc: can't read "); print(path); print("\n"); exit(1); }
    if (srcn + n >= SRC_MAX - 2) { print("cc: the sources are too big\n"); exit(1); }
    at[n] = 0;
    srcn += n + 1;
    return at;
}
static void define(const char* d) {                   // NAME or NAME=value
    struct macro* m = &macros[nmac++];
    int n = 0;
    while (*d && *d != '=') { if (n < 31) m->name[n++] = *d; d++; }
    m->name[n] = 0;
    m->text = mpos;
    if (!*d) mtext[mpos++] = '1'; else d++;
    while (*d && mpos < 7990) mtext[mpos++] = *d++;
    mtext[mpos++] = 0;
}

// a project.conf: lines "name = value". files: the sources, out: the program, define: NAME=value ...
// lines after [name] are for that configuration only; want: the one to build, 0 = the first
static void project(const char* path, const char* want, char* outname) {
    char dir[128], key[16], word[128];
    int n = strlen(path), mine = 1, seen = 0;
    if (n > 127) { print("cc: the path is too long\n"); exit(1); }
    strcpy_(dir, path);
    while (n > 0 && dir[n - 1] != '/') n--;
    dir[n] = 0;
    char* s = load(path);
    while (*s) {
        while (*s == ' ' || *s == '\t' || *s == '\r' || *s == '\n') s++;
        n = 0;
        if (*s == '[') {
            s++;
            while (*s && *s != ']' && *s != '\n') { if (n < 127) word[n++] = *s; s++; }
            word[n] = 0;
            mine = want ? !strcmp(word, want) : !seen;
            if (mine) seen = 1;
        } else if (*s != '#') {
            while (is_id(*s)) { if (n < 15) key[n++] = *s; s++; }
            key[n] = 0;
            while (*s == ' ' || *s == '=') s++;
            while (*s && *s != '\n' && *s != '\r') {  // the words after the =
                n = 0;
                while (*s && *s != ' ' && *s != '\t' && *s != '\n' && *s != '\r') { if (n < 127) word[n++] = *s; s++; }
                word[n] = 0;
                while (*s == ' ' || *s == '\t') s++;
                if (!mine || !n) continue;
                if (!strcmp(key, "files")) add_file(dir, word);
                if (!strcmp(key, "define")) define(word);
                if (!strcmp(key, "out")) {
                    if (strlen(dir) + n > 127) { print("cc: the path is too long\n"); exit(1); }
                    strcpy_(outname, dir); strcpy_(outname + strlen(dir), word);
                }
            }
        }
        while (*s && *s != '\n') s++;
    }
    if (want && !seen) { print("cc: "); print(path); print(" has no ["); print(want); print("]\n"); exit(1); }
    if (!nfiles) { print("cc: "); print(path); print(" has no files = line\n"); exit(1); }
}

int main(int argc, char** argv) {
    if (argc < 2) { print("usage: cc file.c [more.c ...] [-o program]\n       cc project.conf [configuration]\n"); return 1; }
    char outname[128];
    outname[0] = 0;
    int len = strlen(argv[1]);
    if (len > 5 && !strcmp(argv[1] + len - 5, ".conf")) project(argv[1], argc > 2 ? argv[2] : 0, outname);
    else for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "-o") && i + 1 < argc) {
            i++;
            if (strlen(argv[i]) > 127) { print("cc: the path is too long\n"); return 1; }
            strcpy_(outname, argv[i]);
        } else add_file("", argv[i]);
    }
    if (!nfiles) { print("cc: no source file\n"); return 1; }
    if (!outname[0]) {                                // the first file without its .c
        int n = strlen(files[0].path);
        if (n < 3 || strcmp(files[0].path + n - 2, ".c")) { print("cc: the file name should end in .c\n"); return 1; }
        strcpy_(outname, files[0].path);
        outname[n - 2] = 0;
    }

    // the start: main(argc, argv), then exit with what main returned
    es("\xff\x74\x24\x04\xff\x74\x24\x0c", 8);        // push [esp+4] (argc); push [esp+12] (argv)
    struct sym* m = add(gs, &ngs, 600, "main", G_FUNC);
    e1(0xE8); calls[ncall].at = cp; calls[ncall].f = m; ncall++; e4(0);
    es("\x89\xc3\x31\xc0\xcd\x80", 6);                // mov ebx, eax; xor eax, eax; int 0x80 (exit)

    in_lib = 1; compile(lib);
    in_lib = 0;
    // shortcut: the files share every name, static ones too; give each file its own list when projects grow
    for (cur = 0; cur < nfiles; cur++) { fname = files[cur].path; files[cur].text = load(fname); compile(files[cur].text); }

    // layout: headers, code, data, strings, then the zeroed variables (not in the file)
    int code_at = HDR, data_at = HDR + ((cp + 3) & ~3), str_at = data_at + dp, file = str_at + sp;
    if (file > OUT_MAX) { print("cc: the program is too big for a kittix file (64 kb)\n"); return 1; }
    int bss_at = (file + 3) & ~3;
    for (int i = 0; i < ncall; i++) {
        const char* name = calls[i].f->name;
        fname = files[calls[i].file].path; text0 = files[calls[i].file].text;
        if (calls[i].f->val < 0 && calls[i].f == m) { print(fname); print(": error: there is no main function\n"); return 1; }
        if (calls[i].f->val < 0) {
            near_start(name);
            for (int j = ngs - 1; j >= 0; j--) if (gs[j].kind == G_FUNC && gs[j].val >= 0) near(name, gs[j].name);
            fail_at(calls[i].src, calls[i].line, "function used but never written:", name);
        }
        patch(calls[i].at, calls[i].f->val);
    }
    for (int i = 0; i < nfix; i++) {
        struct fix* f = &fixes[i];
        int base = f->region == R_DATA ? data_at : f->region == R_STR ? str_at : bss_at;
        put4(f->in_data ? data : code, f->at, BASE + base + f->off);
    }
    for (int i = 0; i < 512; i++) out[i] = 0;
    out[0] = 0x7F; out[1] = 'E'; out[2] = 'L'; out[3] = 'F'; out[4] = 1; out[5] = 1; out[6] = 1;
    out[16] = 2; out[18] = 3; out[20] = 1;            // executable, x86, version 1
    put4(out, 24, BASE + code_at);                    // entry: the start code
    put4(out, 28, 52);                                // program headers right after this one
    out[40] = 52; out[42] = 32; out[44] = 1;          // header size, program header size, 1 of them
    put4(out, 52, 1);                                 // PT_LOAD: the whole file plus the zeroed part
    put4(out, 56, 0); put4(out, 60, BASE); put4(out, 64, BASE);
    put4(out, 68, file); put4(out, 72, bss_at + bp); put4(out, 76, 7); put4(out, 80, 4096);
    for (int i = 0; i < cp; i++) out[code_at + i] = code[i];
    for (int i = 0; i < dp; i++) out[data_at + i] = data[i];
    for (int i = 0; i < sp; i++) out[str_at + i] = strs[i];
    if (writefile(outname, (char*)out, file) < 0) { print("cc: can't write "); print(outname); print("\n"); return 1; }
    print("cc: wrote "); print(outname); print(" ("); print_int(file); print(" bytes). run it with ");
    if (outname[0] != '/' && outname[0] != '.') print("./");
    print(outname); print("\n");
    return 0;
}
