// web_style.h - the browser's css: stylesheets -> what one element looks like. part of wm.c (included there).
//
// web_css_load / web_css_linked parse stylesheets into rules. web_style(tag, ...) gives an element its
// style: what it inherits (struct web_st), then its own box (struct web_bx), from the browser's defaults,
// html attributes, matching rules (weakest first) and style="". web_layout.h turns that into places.
//
// a selector is up to six parts, each a tag, .classes, #id or a mix (p.note), joined by a space (inside)
// or > (directly inside). @media blocks are judged by the window's width when the page is rendered.
// [attr], :not() of one thing, :first-child, :link and :root work too.
// shortcut: rules with + ~ or another pseudo-class are skipped, and "a b" tries only the nearest a; go
// further if sites need it.
#pragma once

enum { web_css_max = 16000, web_css_txt_max = 2048 * 1024, web_anc_max = 200, web_cls_max = 1024, web_sheets_max = 24, web_vars_max = 1200, web_parts = 6, web_gr_max = 24 };   // web_gr_max: columns in a grid

// lengths are pixels; percentages are w_pct + the number; w_auto: auto, or something we can't work out
#define w_auto 0x40000000
#define w_pct  0x20000000
static int w_is_pct(int v) { return v > w_pct / 2 && v < w_auto / 4 * 3; }
static int w_of(int v, int whole) { return w_is_pct(v) ? whole * (v - w_pct) / 100 : v; }   // not for w_auto

// a * b / c without overflowing in between (the kernel has no 64-bit division). c <= 0 gives 0
static int web_part(int a, int b, int c) {
    int neg = (a < 0) != (b < 0);
    uint32_t lo, hi, r;
    if (c <= 0) return 0;
    __asm__("mull %3" : "=a"(lo), "=d"(hi) : "0"((uint32_t)(a < 0 ? -a : a)), "r"((uint32_t)(b < 0 ? -b : b)));
    if (hi >= (uint32_t)c / 4 + 1 || hi >= (uint32_t)c) return neg ? -0x3FFFFFFF : 0x3FFFFFFF;
    __asm__("divl %3" : "=a"(r), "=d"(hi) : "0"(lo), "r"((uint32_t)c), "1"(hi));
    return neg ? -(int)(r & 0x7FFFFFFF) : (int)(r & 0x7FFFFFFF);
}

enum { d_inline, d_iblock, d_block, d_flex, d_grid, d_table, d_group, d_row, d_cell, d_none, d_contents };   // contents: no box, what's in it belongs to the parent
struct web_st {                                       // inherited by what's inside
    short px;                                         // font size
    uint8_t bold, ital, mono, under, upper, list;     // list: 0 no markers, 1 bullets, 2 numbers
    uint8_t align, ws;                                // align: 0 left, 1 centre, 2 right. ws: 1 pre, 2 nowrap
    uint8_t centre;                                   // in a <center>: tables and boxes are centred too
    int fg, bg, ibg;                                  // bg: the colour behind the text, ibg: painted behind the text itself (-1: no)
};
struct web_bx {                                       // the element's own box
    uint8_t disp, flt, clr, hide, abs, op0, ovh, scr, clip, dircol, wrap, just, mid;   // flt: 1 left, 2 right. just: 0 start, 1 centre, 2 end, 3 between
    int maxh;                                         // scr: scrolls by itself when taller than this (0 = any height)
    int grow, gap, rgap, w, maxw, h, left, top, bg, bcol;
    int m[4], p[4], b[4];                             // margin, padding, border: top, right, bottom, left
    int ncol, track[web_gr_max];                              // grid columns: px, or -weight; ncol -1: as many of track[0] as fit
    const char* areas; uint32_t area; int c0, cspan, r0, rspan;  // a grid's "a b" "c d", and in one: its area's name, or its first column (from 1; 0: the next free) and how many (-1: to the end); r0, rspan: the same for rows
    int pad;                                          // a table's cellpadding
};

static int web_vw = 800;                              // the page's width, for @media and vw

struct web_css_part { int tag, cls, id, att, child; };     // strings in web_css_txt (0 = any); att: tests (web_css_test); child: > before the part to its right
static struct { struct web_css_part p[web_parts]; int n, spec, a, b, next; } web_css[web_css_max];   // p[0]: the element. declarations: [a, b)
static int web_css_head[512];                         // rules by their id, else first class, else tag (+1, 0 = none); next: the chain
static char web_css_txt[web_css_txt_max];             // [0] is the empty string
static int web_ncss, web_css_len = 1, web_css_n0, web_css_len0 = 1, web_nvars, web_nvars0;   // ..0: how much of it is from linked files
static struct { uint32_t hash; int val; } web_vars[web_vars_max];   // --names set on :root, html or body
static struct { char tag[16], cls[web_cls_max], id[48]; const char* a; int an, first, kids; struct web_st st; int node, gap, mgap; } web_anc[web_anc_max];   // the open elements; [0] is the page
static int web_first;                                 // the element web_style() last looked at is its parent's first
static int web_nanc, web_deep;                        // web_deep: elements opened beyond web_anc_max
static char web_sheets[web_sheets_max][web_url_max];  // linked stylesheets, loaded one by one after the page (web_poll)
static int web_nsheets, web_sheet_next;

static int web_css_ws(char c) { return c == ' ' || c == '\n' || c == '\r' || c == '\t' || c == '\f'; }
static uint32_t web_hash(const char* s, int n) { uint32_t h = 2166136261u; while (n--) h = (h ^ (uint8_t)*s++) * 16777619u; return h ^ h >> 15; }

// ---------------------------------------------------------------- values
// a colour -> 0xRRGGBB, -1 = not one, -2 = see-through
static int web_color(const char* v) {
    static const struct { const char* n; int c; } names[] = {
        { "black", 0 }, { "white", 0xFFFFFF }, { "red", 0xFF0000 }, { "green", 0x008000 }, { "blue", 0x0000FF }, { "navy", 0x000080 },
        { "maroon", 0x800000 }, { "purple", 0x800080 }, { "teal", 0x008080 }, { "gray", 0x808080 }, { "grey", 0x808080 }, { "silver", 0xC0C0C0 },
        { "olive", 0x808000 }, { "orange", 0xFFA500 }, { "yellow", 0xFFFF00 }, { "brown", 0xA52A2A }, { "pink", 0xFFC0CB }, { "lime", 0x00FF00 },
        { "aqua", 0x00FFFF }, { "cyan", 0x00FFFF }, { "fuchsia", 0xFF00FF }, { "magenta", 0xFF00FF }, { "gold", 0xFFD700 }, { "tan", 0xD2B48C },
        { "darkred", 0x8B0000 }, { "darkgreen", 0x006400 }, { "darkblue", 0x00008B }, { "darkgray", 0xA9A9A9 }, { "darkgrey", 0xA9A9A9 },
        { "lightgray", 0xD3D3D3 }, { "lightgrey", 0xD3D3D3 }, { "lightblue", 0xADD8E6 }, { "lightyellow", 0xFFFFE0 }, { "lightgreen", 0x90EE90 },
        { "dimgray", 0x696969 }, { "whitesmoke", 0xF5F5F5 }, { "gainsboro", 0xDCDCDC }, { "beige", 0xF5F5DC }, { "ivory", 0xFFFFF0 },
        { "crimson", 0xDC143C }, { "tomato", 0xFF6347 }, { "coral", 0xFF7F50 }, { "salmon", 0xFA8072 }, { "indigo", 0x4B0082 }, { "violet", 0xEE82EE },
        { "steelblue", 0x4682B4 }, { "royalblue", 0x4169E1 }, { "dodgerblue", 0x1E90FF }, { "skyblue", 0x87CEEB }, { "aliceblue", 0xF0F8FF },
        { "slategray", 0x708090 }, { "firebrick", 0xB22222 }, { "chocolate", 0xD2691E }, { "khaki", 0xF0E68C }, { "lavender", 0xE6E6FA },
        { "transparent", -2 },
    };
    while (*v == ' ') v++;
    if (*v == '#') {
        int n = 0, d[8];
        for (v++; n < 8 && ((*v >= '0' && *v <= '9') || (lc(*v) >= 'a' && lc(*v) <= 'f')); v++) d[n++] = *v <= '9' ? *v - '0' : lc(*v) - 87;
        if (n == 3 || n == 4) return n == 4 && d[3] < 4 ? -2 : (d[0] * 17) << 16 | (d[1] * 17) << 8 | (d[2] * 17);
        if (n == 6 || n == 8) return n == 8 && d[6] < 4 ? -2 : d[0] << 20 | d[1] << 16 | d[2] << 12 | d[3] << 8 | d[4] << 4 | d[5];
        return -1;
    }
    int rgb = !memcmp(v, "rgb", 3), hsl = !memcmp(v, "hsl", 3);
    if (rgb || hsl) {                                 // rgb(1, 2, 3), rgb(1 2 3 / 50%), hsl(210, 50%, 40%)
        int c[4] = { 0, 0, 0, 100 }, n = 0;
        for (; *v && *v != ')' && *v != ';' && n < 4; ) {
            if (!((*v >= '0' && *v <= '9') || *v == '.')) { v++; continue; }
            int x = 0, f = 0, fd = 1;
            while (*v >= '0' && *v <= '9') { if (x < 100000) x = x * 10 + *v - '0'; v++; }
            if (*v == '.') for (v++; *v >= '0' && *v <= '9'; v++) if (fd < 100) { f = f * 10 + *v - '0'; fd *= 10; }
            if (n == 3) x = *v == '%' ? x : x * 100 + f * 100 / fd;
            else if (rgb && *v == '%') x = x * 255 / 100;
            c[n++] = x;
        }
        if (n < 3) return -1;
        if (c[3] < 25) return -2;
        if (rgb) return (c[0] > 255 ? 255 : c[0]) << 16 | (c[1] > 255 ? 255 : c[1]) << 8 | (c[2] > 255 ? 255 : c[2]);
        int h = c[0] % 360, l = c[2] > 100 ? 100 : c[2], s = c[1] > 100 ? 100 : c[1];
        int q = (100 - (2 * l > 100 ? 2 * l - 100 : 100 - 2 * l)) * s / 100, k = h % 120 - 60, x = q * (60 - (k < 0 ? -k : k)) / 60, m = l - q / 2;
        int t[3] = { 0, 0, 0 }, a = h / 60;
        t[((a + 1) / 2) % 3] = q; t[(7 - a) % 3] = x;  // the strongest channel, and the one between
        return (t[0] + m) * 255 / 100 << 16 | (t[1] + m) * 255 / 100 << 8 | (t[2] + m) * 255 / 100;
    }
    for (int i = 0; i < (int)(sizeof names / sizeof names[0]); i++) {
        int k = 0;
        while (names[i].n[k] && names[i].n[k] == lc(v[k])) k++;
        if (!names[i].n[k] && !(lc(v[k]) >= 'a' && lc(v[k]) <= 'z')) return names[i].c;
    }
    return -1;
}
static int web_lum(int c) { return ((c >> 16 & 255) * 3 + (c >> 8 & 255) * 6 + (c & 255)) / 10; }

// a length at v. em: what 1em is. calc(), min() and such count as their first length
static int web_len(const char* v, int em) {
    while (*v == ' ') v++;
    for (int i = 0; i < 12 && v[i] && v[i] != ' '; i++) if (v[i] == '(') { v += i + 1; i = -1; }
    int neg = *v == '-';
    if (*v == '-' || *v == '+') v++;
    if (!((*v >= '0' && *v <= '9') || (*v == '.' && v[1] >= '0' && v[1] <= '9'))) return w_auto;
    int n = 0, f = 0;
    while (*v >= '0' && *v <= '9') { if (n < 100000) n = n * 10 + *v - '0'; v++; }
    if (*v == '.') { v++; for (int d = 10; *v >= '0' && *v <= '9'; v++, d /= 10) f += (*v - '0') * d; }
    int h = (n * 100 + f) * (neg ? -1 : 1);           // hundredths
    if (*v == '%') return w_pct + (h / 100 > 1000 ? 1000 : h / 100 < -1000 ? -1000 : h / 100);
    if (*v == 'r' && v[1] == 'e') return h * 16 / 100;
    if (*v == 'e' && v[1] == 'm') return h * em / 100;
    if ((*v == 'e' && v[1] == 'x') || (*v == 'c' && v[1] == 'h')) return h * em / 200;
    if (*v == 'p' && v[1] == 't') return h * 4 / 300;
    if (*v == 'v' && v[1] == 'h') return h * 6 / 100;
    if (*v == 'v') return h / 100 * web_vw / 100;
    return h / 100;
}
// the next space-separated word of *p (brackets keep theirs). 0 = no more
static int web_word(const char** p, char* out, int max) {
    const char* s = *p; int n = 0, deep = 0;
    while (*s == ' ') s++;
    for (; *s && (deep || *s != ' '); s++) { if (*s == '(') deep++; if (*s == ')') deep--; if (n < max - 1) out[n++] = *s; }
    out[n] = 0; *p = s;
    return n;
}

// v with its var(--x, or this) replaced by what --x is
static void web_var(const char* v, char* out, int max, int deep) {
    int n = 0;
    for (; *v && n < max - 1; v++) {
        if (memcmp(v, "var(", 4)) { out[n++] = *v; continue; }
        v += 4; while (*v == ' ') v++;
        const char* nm = v; while (*v && *v != ',' && *v != ')' && *v != ' ') v++;
        uint32_t h = web_hash(nm, (int)(v - nm));
        while (*v == ' ') v++;
        const char* or_ = *v == ',' ? v + 1 : 0;
        for (int d = 1; *v; v++) { if (*v == '(') d++; if (*v == ')' && !--d) break; }
        int i = web_nvars - 1;                        // the last one set wins
        while (i >= 0 && web_vars[i].hash != h) i--;
        if (deep < 6 && (i >= 0 || or_)) {
            char t[200]; int l = 0;
            if (i >= 0) { const char* s = web_css_txt + web_vars[i].val; while (s[l] && l < 199) { t[l] = s[l]; l++; } }
            else while (or_ < v && l < 199) t[l++] = *or_++;
            t[l] = 0;
            web_var(t, out + n, max - n, deep + 1);
            n += (int)strlen(out + n);
        }
        if (!*v) break;
    }
    out[n] = 0;
}

// ---------------------------------------------------------------- stylesheets
static int web_css_str(const char* p, int n) {        // keeps a string: its place, 0 = no room
    if (web_css_len + n + 1 > web_css_txt_max) return 0;
    int at = web_css_len;
    memcpy(web_css_txt + at, p, (uint32_t)n); web_css_txt[at + n] = 0;
    web_css_len += n + 1;
    return at;
}
// one more test for a part, in t: "+" or "-" (must not), a kind (= ~ ^ $ * | like css's, "?" has it, "t" the tag,
// "f" first child), then the attribute's name and the value as strings
static int web_css_test(char* t, int* n, int not, char kind, const char* nm, int nl, const char* v, int vl) {
    if (*n + nl + vl + 5 > 240) return 0;
    t[(*n)++] = not ? '-' : '+'; t[(*n)++] = kind;
    memcpy(t + *n, nm, (uint32_t)nl); *n += nl; t[(*n)++] = 0;
    memcpy(t + *n, v, (uint32_t)vl); *n += vl; t[(*n)++] = 0;
    return 1;
}
static int web_css_nmch(char c) { return (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-' || c == '_' || c == '\\' || c < 0; }
// what p starts with, a .class, #id, [attr], tag or :pseudo, as a test. returns how long it was, 0 = can't
static int web_css_simple(const char* p, int n, int not, char* t, int* tn) {
    int i = 1, l = 0;
    if (p[0] == '[') {
        while (i < n && p[i] == ' ') i++;
        int a = i; while (i < n && web_css_nmch(p[i])) i++;
        int al = i - a; char k = '?';
        while (i < n && p[i] == ' ') i++;
        if (i < n && p[i] != ']') { k = p[i++]; if (k != '=' && (i >= n || p[i++] != '=')) return 0; }
        while (i < n && p[i] == ' ') i++;
        char q = i < n && (p[i] == '"' || p[i] == '\'') ? p[i++] : 0;
        int v = i; while (i < n && (q ? p[i] != q : p[i] != ']' && p[i] != ' ')) i++;
        int vl = i - v;
        while (i < n && p[i] != ']') i++;
        return i < n && al && web_css_test(t, tn, not, k, p + a, al, p + v, vl) ? i + 1 : 0;
    }
    int bare = p[0] != '.' && p[0] != '#' && p[0] != ':';
    i = !bare;
    while (i + l < n && web_css_nmch(p[i + l])) { if (p[i + l] == '\\') return 0; l++; }
    if (!l) return 0;
    const char* w = p + i;
    if (bare) return web_css_test(t, tn, not, 't', w, l, "", 0) ? l : 0;
    if (p[0] == '.') return web_css_test(t, tn, not, '~', "class", 5, w, l) ? l + 1 : 0;
    if (p[0] == '#') return web_css_test(t, tn, not, '=', "id", 2, w, l) ? l + 1 : 0;
    if (l == 11 && !memcmp(w, "first-child", 11)) return web_css_test(t, tn, not, 'f', "", 0, "", 0) ? l + 1 : 0;
    if (!not) return 0;                               // nothing is ever hovered, focused...: "not" always holds
    static const char* const never[] = { "hover", "focus", "active", "focus-visible", "focus-within", "target", "visited", "checked", "disabled", "empty", 0 };
    for (int k = 0; never[k]; k++) if ((int)strlen(never[k]) == l && !memcmp(never[k], w, (uint32_t)l)) return l + 1;
    return 0;
}
static int web_css_one(const char* p, int n, struct web_css_part* o, int* spec) {   // one part, lower case. 0 = can't
    int i = 0;
    o->tag = o->cls = o->id = o->att = 0;
    if (i < n && p[i] == '*') i++;
    while (i < n && ((p[i] >= 'a' && p[i] <= 'z') || (p[i] >= '0' && p[i] <= '9'))) i++;
    if (i > 15) return 0;
    if (i && p[0] != '*') { if (!(o->tag = web_css_str(p, i))) return 0; *spec += 1; }
    char cls[120], tst[240]; int cn = 0, tn = 0;
    while (i < n) {
        char kind = p[i], nm[64]; int l = 0;
        if (kind == '[') {
            int k = web_css_simple(p + i, n - i, 0, tst, &tn);
            if (!k) return 0;
            i += k; *spec += 10;
            continue;
        }
        int at = i++;
        while (i < n && web_css_nmch(p[i])) {
            if (p[i] == '\\' && i + 1 < n) i++;        // .md\:flex is the class md:flex
            if (l == 63) return 0;
            nm[l++] = p[i++];
        }
        nm[l] = 0;
        if (kind == ':') {
            if (!strcmp(nm, "link") || !strcmp(nm, "any-link")) { *spec += 10; if (!o->tag) o->tag = web_css_str("a", 1); continue; }
            if (!strcmp(nm, "root")) { *spec += 10; o->tag = web_css_str("html", 4); continue; }
            if (!strcmp(nm, "first-child")) { if (!web_css_simple(p + at, i - at, 0, tst, &tn)) return 0; *spec += 10; continue; }
            if (strcmp(nm, "not") || i >= n || p[i] != '(') return 0;
            for (i++; i < n && p[i] != ')'; ) {       // each of a comma list must not hold
                if (p[i] == ' ' || p[i] == ',') { i++; continue; }
                int k = web_css_simple(p + i, n - i, 1, tst, &tn);
                if (!k) return 0;
                i += k;
                while (i < n && p[i] == ' ') i++;
                if (i >= n || (p[i] != ',' && p[i] != ')')) return 0;
            }
            i++; *spec += 10;
            continue;
        }
        if (!l || (kind != '.' && kind != '#')) return 0;
        if (kind == '#') { if (o->id || !(o->id = web_css_str(nm, l))) return 0; *spec += 100; continue; }
        if (cn + l + 2 > (int)sizeof cls) return 0;
        if (cn) cls[cn++] = ' ';
        memcpy(cls + cn, nm, (uint32_t)l); cn += l;
        *spec += 10;
    }
    if (tn && !(o->att = web_css_str(tst, tn))) return 0;
    return !cn || (o->cls = web_css_str(cls, cn)) != 0;
}
static void web_css_chain(int r) {                    // puts rule r in its list
    const struct web_css_part* q = &web_css[r].p[0];
    const char* k = web_css_txt + (q->id ? q->id : q->cls ? q->cls : q->tag);
    int l = 0; while (k[l] && k[l] != ' ') l++;
    int* h = &web_css_head[web_hash(k, l) & 511];
    web_css[r].next = *h; *h = r + 1;
}
static void web_css_sel(const char* s, int n, int a, int b, int spec) {   // adds the rule "s { [a, b) }"
    char low[200];
    int from[web_parts], to[web_parts], child[web_parts], k = 0, gt = 0;
    while (n && web_css_ws(*s)) { s++; n--; }
    if (!n || n >= (int)sizeof low || web_ncss >= web_css_max) return;
    for (int i = 0; i < n; i++) low[i] = (char)lc(s[i]);
    for (int i = 0; i < n; ) {
        if (web_css_ws(low[i])) { i++; continue; }
        if (low[i] == '>') { gt = 1; i++; continue; }
        if (k == web_parts) return;
        from[k] = i;
        for (int d = 0; i < n && (d || (!web_css_ws(low[i]) && low[i] != '>')); i++) { if (low[i] == '(' || low[i] == '[') d++; if (low[i] == ')' || low[i] == ']') d--; }
        to[k] = i; child[k++] = gt; gt = 0;
    }
    if (!k) return;
    int keep = web_css_len;
    for (int i = 0; i < k; i++) {                     // right to left: the element first
        int j = k - 1 - i;
        struct web_css_part* o = &web_css[web_ncss].p[i];
        if (!web_css_one(low + from[j], to[j] - from[j], o, &spec)) { web_css_len = keep; return; }
        o->child = i ? child[j + 1] : 0;
    }
    web_css[web_ncss].n = k; web_css[web_ncss].spec = spec; web_css[web_ncss].a = a; web_css[web_ncss].b = b;
    web_css_chain(web_ncss++);
}
// a rule's declarations that matter here, as "name\0value\0" pairs in web_css_txt. 0 = none.
// imp: only the !important ones, or only the others. vars: also keep the --names
static int web_css_decls(const char* s, int n, int* a, int* b, int imp, int vars) {
    static const char* const known[] = { "color", "background", "background-color", "text-align", "text-decoration", "text-decoration-line", "text-transform",
        "font", "font-size", "font-weight", "font-style", "font-family", "display", "visibility", "opacity", "position", "left", "top", "clip", "clip-path",
        "overflow", "overflow-y", "max-height", "white-space", "float", "clear", "width", "max-width", "height", "gap", "grid-gap", "column-gap", "row-gap", "margin", "margin-top", "margin-right", "margin-bottom",
        "margin-left", "margin-inline", "margin-block", "padding", "padding-top", "padding-right", "padding-bottom", "padding-left", "padding-inline",
        "padding-block", "border", "border-top", "border-right", "border-bottom", "border-left", "border-width", "border-color", "border-style",
        "list-style", "list-style-type", "flex", "flex-grow", "flex-basis", "flex-direction", "flex-flow", "flex-wrap", "justify-content", "align-items",
        "grid-template-columns", "grid-template", "grid-template-areas", "grid-area", "grid-column", "grid-row", 0 };
    *a = web_css_len;
    for (int i = 0; i < n; i++) {
        while (i < n && web_css_ws(s[i])) i++;
        char nm[64], v[300]; int k = 0, l = 0, bang = 0, deep = 0;
        while (i < n && s[i] != ':' && s[i] != ';' && s[i] != '{') { if (k < 63 && !web_css_ws(s[i])) nm[k++] = (char)lc(s[i]); i++; }
        nm[k] = 0;
        if (i < n && s[i] == '{') { for (int d = 1; ++i < n && d; ) { if (s[i] == '{') d++; if (s[i] == '}') d--; } i--; continue; }   // a nested rule
        if (i >= n || s[i] == ';') continue;
        i++;
        while (i < n && web_css_ws(s[i])) i++;
        for (; i < n && (deep || s[i] != ';'); i++) {
            if (s[i] == '(') deep++;
            if (s[i] == ')' && deep) deep--;
            if (s[i] == '!') bang = 1;
            if (!bang && l < 299) v[l++] = web_css_ws(s[i]) ? ' ' : (char)lc(s[i]);
        }
        while (l && v[l - 1] == ' ') l--;
        if (!l || l == 299) continue;                 // a data: address, most likely
        if (nm[0] == '-' && nm[1] == '-') {
            if (vars && !imp && web_nvars < web_vars_max) { int at = web_css_str(v, l); if (at) { web_vars[web_nvars].hash = web_hash(nm, k); web_vars[web_nvars++].val = at; *a = *a == at ? web_css_len : *a; } }
            continue;
        }
        if (bang != imp || !web_is(nm, known) || web_css_len + k + l + 3 > web_css_txt_max) continue;
        if (!web_css_str(nm, k) || !web_css_str(v, l)) break;
    }
    *b = web_css_len;
    return *b > *a;
}
// does one "(feature: value)" of a media query hold here?
static int web_css_feature(const char* t) {
    if (web_has(t, "min-width") || web_has(t, "max-width")) {
        const char* v = t; while (*v && *v != ':') v++;
        int px = *v ? web_len(v + 1, 16) : 0;
        return px != w_auto && (web_has(t, "min-width") ? web_vw >= px : web_vw <= px);
    }
    if (web_has(t, "width") && (web_has(t, "<") || web_has(t, ">"))) {   // (width >= 600px), (400px < width <= 800px)
        const char* w = t; while (memcmp(w, "width", 5)) w++;
        const char* r = w + 5; while (*r == ' ') r++;
        if (*r == '<' || *r == '>') { int lt = *r == '<', px = web_len(r + (r[1] == '=' ? 2 : 1), 16); if (px == w_auto || (lt ? web_vw > px : web_vw < px)) return 0; }
        const char* l = w; while (l > t && *l != '<' && *l != '>') l--;
        if (*l == '<' || *l == '>') { int px = web_len(t, 16); if (px == w_auto || (*l == '<' ? web_vw < px : web_vw > px)) return 0; }
        return 1;
    }
    if (web_has(t, "min-height")) return 1;
    return web_has(t, "scheme: light") || web_has(t, "scheme:light") || web_has(t, "hover:hover") || web_has(t, "hover: hover") ||
           web_has(t, "landscape") || web_has(t, "pointer:fine") || web_has(t, "pointer: fine") || web_has(t, "reduced-motion");
}
static int web_css_media(const char* s, int n) {      // does "@media ...", "@supports ..." or "@layer ..." count here?
    char t[240];
    if (n >= (int)sizeof t) return 0;
    for (int i = 0; i < n; i++) t[i] = web_css_ws(s[i]) ? ' ' : (char)lc(s[i]);
    t[n] = 0;
    if (!memcmp(t, "@layer", 6)) return 1;
    if (!memcmp(t, "@supports", 9)) return !web_has(t, " not ") && !web_has(t, "-moz-") && !web_has(t, "-ms-");
    if (memcmp(t, "@media", 6)) return 0;
    for (char* p = t + 6; *p; ) {                     // any of the comma list
        int ok = 1;
        char* e = p; while (*e && *e != ',') e++;
        char was = *e; *e = 0;
        if (web_has(p, "print") || web_has(p, "speech") || web_has(p, "not ")) ok = 0;
        for (char* q = p; *q && ok; q++) if (*q == '(' && q[1] != '(') {
            char* z = q; while (*z && *z != ')') z++;
            char w = *z; *z = 0;
            ok = web_css_feature(q + 1);
            *z = w;
            q = z; if (!*q) break;
        }
        if (ok) return 1;
        *e = was;
        p = *e ? e + 1 : e;
    }
    return 0;
}
static void web_css_block(const char* s, int n, int deep) {   // the text of one stylesheet
    int i = 0;
    while (i < n) {
        while (i < n && (web_css_ws(s[i]) || s[i] == '}')) i++;
        if (i + 1 < n && s[i] == '/' && s[i + 1] == '*') {   // a comment
            for (i += 2; i + 1 < n && !(s[i] == '*' && s[i + 1] == '/'); i++) {}
            i += 2;
            continue;
        }
        if (i + 1 < n && s[i] == '<' && s[i + 1] == '!') { i += 4; continue; }   // <!-- around old stylesheets
        if (i + 2 < n && s[i] == '-' && s[i + 1] == '-' && s[i + 2] == '>') { i += 3; continue; }
        int sa = i, depth = 1;
        while (i < n && s[i] != '{' && s[i] != ';') i++;
        if (i >= n) return;
        int se = i;
        if (s[i] == ';') { i++; continue; }           // @import ...;
        int da = ++i;
        for (; i < n && depth; i++) { if (s[i] == '{') depth++; else if (s[i] == '}') depth--; }
        int de = depth ? n : i - 1;
        if (s[sa] == '@') { if (deep < 8 && web_css_media(s + sa, se - sa)) web_css_block(s + da, de - da, deep + 1); continue; }   // other @rules: skipped
        int vars = 0;                                 // are its --names for the whole page?
        for (int x = sa; x < se; x++) {
            int y = x; while (y < se && s[y] != ',') y++;
            while (x < y && web_css_ws(s[x])) x++;
            int l = y - x; while (l && web_css_ws(s[x + l - 1])) l--;
            vars |= (l == 5 && !memcmp(s + x, ":root", 5)) || (l == 4 && (!memcmp(s + x, "html", 4) || !memcmp(s + x, "body", 4)));
            x = y;
        }
        for (int imp = 0; imp < 2; imp++) {
            int a, b, keep = web_css_len, rules = web_ncss;
            if (web_css_decls(s + da, de - da, &a, &b, imp, vars))
                for (int x = sa; x < se; ) {          // each selector of a comma list
                    int y = x, d = 0; while (y < se && (d || s[y] != ',')) { if (s[y] == '(') d++; if (s[y] == ')') d--; y++; }
                    web_css_sel(s + x, y - x, a, b, imp ? 1000000 : 0);
                    x = y + 1;
                }
            if (web_ncss == rules && !vars) web_css_len = keep;   // nothing uses the text
        }
    }
}
static void web_css_back(void) {                      // keeps only the linked files' rules
    web_ncss = web_css_n0; web_css_len = web_css_len0; web_nvars = web_nvars0;
    memset(web_css_head, 0, sizeof web_css_head);
    for (int r = 0; r < web_ncss; r++) web_css_chain(r);
}
static void web_css_load(const char* s, int n) {      // every <style> block of the page, in order
    web_css_back();
    for (int i = 0; i + 7 < n; i++) {
        if (s[i] != '<' || lc(s[i + 1]) != 's' || lc(s[i + 2]) != 't' || lc(s[i + 3]) != 'y' || lc(s[i + 4]) != 'l' || lc(s[i + 5]) != 'e') continue;
        if (s[i + 6] != '>' && s[i + 6] != ' ' && s[i + 6] != '\n' && s[i + 6] != '\t') continue;
        int a = i + 6;
        while (a < n && s[a] != '>') a++;
        int b = ++a;
        while (b + 7 < n && !(s[b] == '<' && s[b + 1] == '/' && lc(s[b + 2]) == 's' && lc(s[b + 3]) == 't' && lc(s[b + 4]) == 'y')) b++;
        if (b + 7 >= n) return;
        web_css_block(s + a, b - a, 0);
        i = b;
    }
}
static void web_css_reset(void) { web_css_n0 = web_nvars0 = 0; web_css_len0 = 1; web_nsheets = web_sheet_next = 0; }   // a new page
static void web_css_linked(char* s, int n) {          // a linked stylesheet arrived: its rules go before the page's own
    int k = 0;
    for (int i = 0; i < n; i++) {                     // without its comments
        if (s[i] == '/' && i + 1 < n && s[i + 1] == '*') { for (i += 2; i + 1 < n && !(s[i] == '*' && s[i + 1] == '/'); i++) {} i++; continue; }
        s[k++] = s[i];
    }
    web_css_back();
    web_css_block(s, k, 0);
    web_css_n0 = web_ncss; web_css_len0 = web_css_len; web_nvars0 = web_nvars;
}
static void web_css_link(const char* a, int an) {     // a <link> tag: remember it if it is a stylesheet for screens
    static char v[web_url_max], to[web_url_max];
    if (!web_attr(a, an, "rel", v, sizeof v)) return;
    for (int i = 0; v[i]; i++) v[i] = (char)lc(v[i]);
    if (!web_has(v, "stylesheet") || web_has(v, "alternate")) return;
    if (web_attr(a, an, "media", v, sizeof v)) { char q[200]; int n = 0; if (strlen(v) < 180) { strcpy(q, "@media "); strcpy(q + 7, v); n = (int)strlen(q); if (!web_css_media(q, n)) return; } }
    if (web_nsheets == web_sheets_max || !web_attr(a, an, "href", v, sizeof v)) return;
    web_resolve(v, to);
    if (!to[0]) return;
    for (int i = 0; i < web_nsheets; i++) if (!strcmp(web_sheets[i], to)) return;   // known: the page is only being drawn again
    strcpy(web_sheets[web_nsheets++], to);
}

// ---------------------------------------------------------------- one element
static int web_cn, web_is_flex(int node);             // web_layout.h
static int web_has_word(const char* list, const char* w, int wl) {   // w is one of the space-separated words of list
    for (const char* p = list; *p; ) {
        while (*p == ' ') p++;
        const char* e = p; while (*e && *e != ' ') e++;
        if (e - p == wl && !memcmp(p, w, (uint32_t)wl)) return 1;
        p = e;
    }
    return 0;
}
struct web_el { const char *tag, *cls, *id, *a; int an, first; };
static int web_css_holds(const char* t, const struct web_el* e) {   // a part's tests
    static char v[web_cls_max];
    while (*t) {
        int not = t[0] == '-', ok = 0; char k = t[1];
        const char* nm = t + 2, *w = nm + strlen(nm) + 1;
        int wl = (int)strlen(w), l;
        t = w + wl + 1;
        if (k == 't') ok = !strcmp(e->tag, nm);
        else if (k == 'f') ok = e->first;
        else if (k == '?') ok = web_flag(e->a, e->an, nm);
        else if (web_attr(e->a, e->an, nm, v, sizeof v)) {
            for (l = 0; v[l]; l++) v[l] = web_css_ws(v[l]) ? ' ' : (char)lc(v[l]);
            if (k == '=') ok = !strcmp(v, w);
            else if (k == '~') ok = web_has_word(v, w, wl);
            else if (k == '*') ok = wl && web_has(v, w);
            else if (k == '$') ok = wl && l >= wl && !strcmp(v + l - wl, w);
            else ok = wl && !memcmp(v, w, (uint32_t)wl) && (k == '^' || !v[wl] || v[wl] == '-');
        }
        if (ok == not) return 0;
    }
    return 1;
}
static int web_css_fits(const struct web_css_part* r, const struct web_el* e) {
    if (r->tag && strcmp(web_css_txt + r->tag, e->tag)) return 0;
    if (r->id && strcmp(web_css_txt + r->id, e->id)) return 0;
    for (const char* w = web_css_txt + r->cls; *w; ) {   // every class it names
        int l = 0; while (w[l] && w[l] != ' ') l++;
        if (!web_has_word(e->cls, w, l)) return 0;
        w += l; if (*w) w++;
    }
    return !r->att || web_css_holds(web_css_txt + r->att, e);
}
static int web_css_anc(const struct web_css_part* r, int i) {   // the same for an open element
    struct web_el e = { web_anc[i].tag, web_anc[i].cls, web_anc[i].id, web_anc[i].a, web_anc[i].an, web_anc[i].first };
    return web_css_fits(r, &e);
}
static void web_low_attr(const char* a, int an, const char* name, char* out, int max) {
    if (!web_attr(a, an, name, out, max)) out[0] = 0;
    for (int i = 0; out[i]; i++) out[i] = web_css_ws(out[i]) ? ' ' : (char)lc(out[i]);
}

static void web_sides(const char* v, int em, int* o) {   // "1px 2px 3px 4px" and its shorter forms
    char w[4][40]; int n = 0;
    while (n < 4 && web_word(&v, w[n], 40)) n++;
    if (!n) return;
    static const uint8_t from[4][4] = { { 0, 0, 0, 0 }, { 0, 1, 0, 1 }, { 0, 1, 2, 1 }, { 0, 1, 2, 3 } };
    for (int i = 0; i < 4; i++) o[i] = web_len(w[from[n - 1][i]], em);
}
static void web_border(const char* v, int em, struct web_bx* b, int s0, int s1) {   // "1px solid #ccc" for sides s0..s1
    char w[60]; int wd = 1, none = 0;
    while (web_word(&v, w, sizeof w)) {
        int l = w[0] == '.' || (w[0] >= '0' && w[0] <= '9') ? web_len(w, em) : w_auto, c = web_color(w);
        if (l != w_auto) { wd = l > 6 ? 6 : l; if (!wd && w[0] != '0') wd = 1; }
        else if (!strcmp(w, "none") || !strcmp(w, "hidden")) none = 1;
        else if (c >= 0) b->bcol = c;
        else if (c == -2) none = 1;
    }
    for (int i = s0; i <= s1; i++) b->b[i] = none ? 0 : wd;
}
static void web_fontsize(const char* v, struct web_st* s, int par) {
    static const struct { const char* n; int px; } named[] = { { "xx-small", 10 }, { "x-small", 12 }, { "small", 13 }, { "medium", 16 }, { "large", 18 }, { "x-large", 24 }, { "xx-large", 30 } };
    int px = web_len(v, par);
    if (w_is_pct(px)) px = w_of(px, par);
    for (int i = 0; i < 7; i++) if (!strcmp(v, named[i].n)) px = named[i].px;
    if (!strcmp(v, "smaller")) px = par * 5 / 6;
    if (!strcmp(v, "larger")) px = par * 6 / 5;
    if (px != w_auto && px >= 0 && px < 400) s->px = (short)px;
}

// one declaration. par: the element around it
static void web_set(const char* nm, const char* v, struct web_st* s, struct web_bx* b, const struct web_st* par) {
    static char buf[400];
    if (web_has(v, "var(")) { web_var(v, buf, sizeof buf, 0); v = buf; while (*v == ' ') v++; if (!*v) return; }
    int em = s->px, l;
    #define IS(n) (!strcmp(nm, n))
    #define V(n) (!strcmp(v, n))
    if (IS("color")) { int c = V("inherit") ? par->fg : web_color(v); if (c >= 0) s->fg = c; }
    else if (IS("background") || IS("background-color")) {
        if (V("none") || V("inherit") || V("initial") || V("unset")) { b->bg = -1; return; }
        for (const char* p = v; *p; p++) {            // the first colour in it: also does for a gradient
            if (p > v && p[-1] != ' ' && p[-1] != '(' && p[-1] != ',') continue;
            if (!memcmp(p, "url(", 4)) { while (*p && *p != ')') p++; if (!*p) break; continue; }
            int c = web_color(p);
            if (c != -1) { b->bg = c < 0 ? -1 : c; break; }
        }
    }
    else if (IS("text-align")) { if (!V("inherit")) { s->align = web_has(v, "center") ? 1 : V("right") || V("end") ? 2 : 0; s->centre = 0; } }
    else if (IS("text-decoration") || IS("text-decoration-line")) s->under = web_has(v, "underline");
    else if (IS("text-transform")) s->upper = V("uppercase");
    else if (IS("font-size")) web_fontsize(v, s, par->px);
    else if (IS("font-weight")) { if (!V("inherit")) s->bold = V("bold") || V("bolder") || (v[0] >= '6' && v[0] <= '9'); }
    else if (IS("font-style")) { if (!V("inherit")) s->ital = V("italic") || V("oblique"); }
    else if (IS("font-family") || IS("font")) {
        char w[60]; const char* p = v;
        if (nm[4] != '-') { s->bold = s->ital = 0; while (web_word(&p, w, sizeof w)) {
            if (!strcmp(w, "bold") || (w[0] >= '6' && w[0] <= '9' && !w[3])) s->bold = 1;
            else if (!strcmp(w, "italic")) s->ital = 1;
            else if (w[0] >= '0' && w[0] <= '9' && (w[1] == 0 || w[3])) { for (int i = 0; w[i]; i++) if (w[i] == '/') w[i] = 0; web_fontsize(w, s, par->px); break; }
        } }
        int i = 0; while (p[i] && p[i] != ',' && i < 59) { w[i] = p[i]; i++; }
        w[i] = 0;
        if (w[0]) s->mono = web_has(w, "mono") || web_has(w, "courier") || web_has(w, "consolas") || web_has(w, "menlo");
    }
    else if (IS("display")) {
        b->disp = V("none") ? d_none : V("inline") ? d_inline : V("contents") ? d_contents : V("inline-block") || V("inline-flex") || V("inline-grid") || V("inline-table") ? d_iblock : V("flex") || V("-webkit-flex") ? d_flex :
                  V("grid") ? d_grid : V("table") ? d_table : V("table-row") ? d_row : V("table-cell") ? d_cell : web_has(v, "group") ? d_group : V("inherit") || V("revert") ? b->disp : d_block;
    }
    else if (IS("visibility")) b->hide = V("hidden") || V("collapse");
    else if (IS("opacity")) b->op0 = v[0] == '0' && (!v[1] || (v[1] == '.' && v[2] == '0'));
    else if (IS("position")) b->abs = V("absolute") || V("fixed");
    else if (IS("left") || IS("top")) { l = web_len(v, em); if (l != w_auto) *(nm[0] == 'l' ? &b->left : &b->top) = l; }
    else if (IS("clip") || IS("clip-path")) b->clip = web_has(v, "rect(") || web_has(v, "inset(50%") || web_has(v, "inset(100%");
    else if (IS("overflow") || IS("overflow-y")) { if (nm[8] != '-') b->ovh = !web_has(v, "visible"); b->scr = web_has(v, "auto") || web_has(v, "scroll"); }
    else if (IS("max-height")) { l = web_len(v, em); b->maxh = l == w_auto || w_is_pct(l) || web_has(v, "v") || l < 0 ? 0 : l ? l : -1; }   // -1: none of it shows
    else if (IS("white-space")) s->ws = !memcmp(v, "pre", 3) ? 1 : V("nowrap") ? 2 : 0;
    else if (IS("float")) b->flt = V("left") || V("inline-start") ? 1 : V("right") || V("inline-end") ? 2 : 0;
    else if (IS("clear")) b->clr = !V("none");
    else if (IS("width")) b->w = web_len(v, em);
    else if (IS("max-width")) b->maxw = web_len(v, em);
    else if (IS("height")) b->h = web_len(v, em);
    else if (IS("gap") || IS("grid-gap") || IS("column-gap") || IS("row-gap")) {   // gap: rows, then columns
        char w[40];
        for (int k = 0; web_word(&v, w, sizeof w); k++) { l = web_len(w, em); if (l < 0 || l > 200) continue; if (nm[0] == 'r' || (nm[0] == 'g' && !k)) b->rgap = l; if (nm[0] != 'r') b->gap = l; }
    }
    else if (!memcmp(nm, "margin", 6) || !memcmp(nm, "padding", 7)) {
        int* o = nm[0] == 'm' ? b->m : b->p;
        const char* side = nm + (nm[0] == 'm' ? 6 : 7);
        int t[4];
        if (!*side) web_sides(v, em, o);
        else if (!strcmp(side, "-inline")) { web_sides(v, em, t); o[3] = t[0]; o[1] = t[1]; }
        else if (!strcmp(side, "-block")) { web_sides(v, em, t); o[0] = t[0]; o[2] = t[1]; }
        else o[side[1] == 't' ? 0 : side[1] == 'r' ? 1 : side[1] == 'b' ? 2 : 3] = web_len(v, em);
    }
    else if (IS("border")) web_border(v, em, b, 0, 3);
    else if (IS("border-top")) web_border(v, em, b, 0, 0);
    else if (IS("border-right")) web_border(v, em, b, 1, 1);
    else if (IS("border-bottom")) web_border(v, em, b, 2, 2);
    else if (IS("border-left")) web_border(v, em, b, 3, 3);
    else if (IS("border-width")) { web_sides(v, em, b->b); for (int i = 0; i < 4; i++) if (b->b[i] < 0 || b->b[i] > 6) b->b[i] = 1; }
    else if (IS("border-color")) { l = web_color(v); if (l >= 0) b->bcol = l; else if (l == -2) b->b[0] = b->b[1] = b->b[2] = b->b[3] = 0; }
    else if (IS("border-style")) { if (V("none") || V("hidden")) b->b[0] = b->b[1] = b->b[2] = b->b[3] = 0; }
    else if (IS("list-style") || IS("list-style-type")) s->list = web_has(v, "none") ? 0 : web_has(v, "decimal") ? 2 : s->list ? s->list : 1;
    else if (IS("flex") || IS("flex-grow")) {
        b->grow = V("none") || V("initial") ? 0 : V("auto") ? 1 : v[0] >= '0' && v[0] <= '9' ? web_num(v) : 0;
        char w[40]; const char* p = v; int k = 0;
        if (nm[4] != '-') while (web_word(&p, w, sizeof w)) if (++k > 1 && (l = web_len(w, em)) != w_auto && (k == 3 || w[1]) && l) b->w = l;
    }
    else if (IS("flex-basis")) { l = web_len(v, em); if (l != w_auto && l) b->w = l; }
    else if (IS("flex-direction") || IS("flex-flow")) { b->dircol = web_has(v, "column"); if (web_has(v, " wrap")) b->wrap = 1; }
    else if (IS("flex-wrap")) b->wrap = !V("nowrap");
    else if (IS("justify-content")) b->just = V("center") ? 1 : web_has(v, "end") || V("right") ? 2 : web_has(v, "space-") ? 3 : 0;
    else if (IS("align-items")) b->mid = V("center") || V("baseline");
    else if (IS("grid-area") && !(v[0] >= '0' && v[0] <= '9')) { l = 0; while (v[l] && v[l] != ' ' && v[l] != '/') l++; b->area = web_hash(v, l); }
    else if (IS("grid-column") || IS("grid-row")) {   // 2, span 3, 1 / 3, 1 / -1, 2 / span 2
        const char* e = v; while (*e && *e != '/') e++;
        int at = v[0] >= '0' && v[0] <= '9' ? web_num(v) : 0, n = !memcmp(v, "span ", 5) ? web_num(v + 5) : 1;
        if (*e) { e++; while (*e == ' ') e++; n = !memcmp(e, "span ", 5) ? web_num(e + 5) : *e == '-' ? -1 : at ? web_num(e) - at : 1; }
        if (!n || n < -1) n = 1;
        if (at > 60) at = 60;
        if (n > 60) n = 60;
        if (nm[5] == 'c') { b->c0 = at; b->cspan = n; } else { b->r0 = at; b->rspan = n < 1 ? 1 : n; }
    }
    else if (IS("grid-template-areas")) b->areas = v[0] == '"' || v[0] == '\'' ? v : 0;
    else if (IS("grid-template-columns") || IS("grid-template")) {
        if (nm[13] != '-') { if (v[0] == '"' || v[0] == '\'') b->areas = v; while (*v && *v != '/') v++; if (!*v) return; for (v++; *v == ' '; v++) {} }   // rows / columns
        char w[80]; int rep = 1;
        b->ncol = 0;
        if (!memcmp(v, "repeat(", 7)) {               // repeat(3, 1fr), repeat(auto-fill, minmax(200px, 1fr))
            v += 7; while (*v == ' ') v++;
            if (*v == 'a') { while (*v && *v != ',') v++; if (*v) v++; b->ncol = -1; b->track[0] = web_len(v, em); if (b->track[0] < 40 || w_is_pct(b->track[0]) || b->track[0] == w_auto) b->track[0] = 220; return; }
            rep = web_num(v);
            if (rep < 1 || rep > web_gr_max) rep = 1;
            for (int i = 0; i < rep; i++) b->track[i] = -1;
            b->ncol = rep;
            return;
        }
        while (b->ncol < web_gr_max && web_word(&v, w, sizeof w)) {
            if (w[0] == '[') continue;                // a line's name
            l = web_len(w, em);
            b->track[b->ncol++] = web_has(w, "fr") ? (web_has(w, "(") ? -1 : l == w_auto || l < 1 ? -1 : -l) : l == w_auto ? 0 : w_is_pct(l) ? -(l - w_pct) : l;
        }
    }
    #undef IS
    #undef V
}

// what the browser gives a tag before any stylesheet
static void web_defaults(const char* t, const char* a, int an, struct web_st* s, struct web_bx* b, const struct web_st* par) {
    static const char* const blocks[] = { "html", "body", "p", "div", "section", "article", "main", "header", "footer", "nav", "aside", "ul", "ol", "li", "dl", "dt", "dd", "menu",
        "h1", "h2", "h3", "h4", "h5", "h6", "pre", "blockquote", "form", "center", "figure", "figcaption", "caption", "address", "hr", "fieldset", "legend", "details", "summary",
        "hgroup", "search", "dialog", "noscript", 0 };
    #define T(n) (!strcmp(t, n))
    if (web_is(t, blocks)) b->disp = d_block;
    if (t[0] == 'h' && t[1] >= '1' && t[1] <= '6' && !t[2]) {
        static const struct { uint8_t px, top, bot; } h[6] = { { 30, 18, 12 }, { 24, 22, 10 }, { 19, 18, 8 }, { 16, 16, 6 }, { 14, 14, 6 }, { 13, 14, 6 } };
        s->px = h[t[1] - '1'].px; s->bold = 1; b->m[0] = h[t[1] - '1'].top; b->m[2] = h[t[1] - '1'].bot;
    } else if (T("p") || T("dl") || T("figure")) b->m[0] = b->m[2] = s->px * 7 / 8;
    else if (T("ul") || T("ol") || T("menu")) {
        int in = 0; for (int i = 0; i < web_nanc; i++) in |= !strcmp(web_anc[i].tag, "li");   // a list in a list: no gap around it
        b->m[0] = b->m[2] = in ? 0 : s->px * 7 / 8; b->p[3] = 30; s->list = T("ol") ? 2 : 1; s->align = 0;
    }
    else if (T("li")) b->m[2] = 3;
    else if (T("b") || T("strong")) s->bold = 1;
    else if (T("i") || T("em") || T("cite") || T("address") || T("dfn")) s->ital = 1;
    else if (T("u") || T("ins")) s->under = 1;
    else if (T("small") || T("sub") || T("sup")) s->px = (short)(s->px * 13 / 16);
    else if (T("code") || T("kbd") || T("samp") || T("tt")) { s->mono = 1; }
    else if (T("pre")) { s->mono = 1; s->ws = 1; s->px = 14; b->m[0] = b->m[2] = 14; }
    else if (T("blockquote")) { b->m[0] = b->m[2] = 14; b->m[1] = b->m[3] = 28; }
    else if (T("dd")) b->m[3] = 30;
    else if (T("dt")) { s->bold = 1; b->m[0] = 6; }
    else if (T("center")) { s->align = 1; s->centre = 1; }
    else if (T("mark")) b->bg = 0xFFF176;
    else if (T("body")) { b->m[0] = b->m[1] = b->m[2] = b->m[3] = 8; }
    else if (T("fieldset")) { b->b[0] = b->b[1] = b->b[2] = b->b[3] = 1; b->p[0] = b->p[1] = b->p[2] = b->p[3] = 10; b->m[0] = b->m[2] = 8; }
    else if (T("hr")) { b->m[0] = b->m[2] = 10; b->b[0] = 1; b->bcol = 0xB0B0B0; }
    else if (T("table")) { b->disp = d_table; b->pad = 3; s->ws = 0; s->align = 0; }
    else if (T("thead") || T("tbody") || T("tfoot")) b->disp = d_group;
    else if (T("tr")) b->disp = d_row;
    else if (T("td") || T("th")) {
        b->disp = d_cell;
        int pad = 3;
        for (int i = web_nanc - 1; i >= 0; i--) if (!strcmp(web_anc[i].tag, "table")) { pad = web_anc[i].gap; break; }
        b->p[0] = b->p[2] = pad; b->p[1] = b->p[3] = pad > 2 ? pad + 3 : pad;
        if (T("th")) { s->bold = 1; s->align = 1; }
    }
    else if (T("a") && web_attr(a, an, "href", (char[4]){ 0 }, 4)) { s->fg = col_link; s->under = 1; }
    else if (T("button") || T("input") || T("select") || T("textarea")) { s->under = 0; s->ital = 0; s->upper = 0; }
    // html attributes from before stylesheets
    char v[64]; int l;
    if (web_attr(a, an, "align", v, sizeof v)) {
        int al = lc(v[0]) == 'c' || lc(v[0]) == 'm' ? 1 : lc(v[0]) == 'r' ? 2 : 0;
        if (T("table") || T("img") || T("iframe")) {
            if (lc(v[0]) == 'l') b->flt = 1; else if (al == 2) b->flt = 2; else if (al && T("table")) b->m[1] = b->m[3] = w_auto;
        } else { s->align = (uint8_t)al; if (al == 1 && b->disp >= d_block) s->centre = 1; }
    }
    if (web_attr(a, an, "bgcolor", v, sizeof v) && (l = web_color(v)) >= 0) b->bg = l;
    if (T("font") || T("body")) if (web_attr(a, an, T("font") ? "color" : "text", v, sizeof v) && (l = web_color(v)) >= 0) s->fg = l;
    if (T("font") && web_attr(a, an, "size", v, sizeof v)) { static const uint8_t px[8] = { 13, 11, 13, 16, 18, 24, 30, 30 }; int k = v[0] == '-' ? 3 - web_num(v + 1) : v[0] == '+' ? 3 + web_num(v + 1) : web_num(v); s->px = px[k < 1 ? 1 : k > 7 ? 7 : k]; }
    if (T("table") || T("td") || T("th") || T("hr") || T("img")) {
        if (web_attr(a, an, "width", v, sizeof v) && (l = web_len(v, 16)) != w_auto && l) b->w = l;
        if (web_attr(a, an, "height", v, sizeof v) && (l = web_len(v, 16)) != w_auto) b->h = l;
    }
    if (T("table") && web_attr(a, an, "cellpadding", v, sizeof v)) b->pad = web_num(v) > 40 ? 40 : web_num(v);
    if (T("table") && web_attr(a, an, "border", v, sizeof v) && v[0] != '0') { b->b[0] = b->b[1] = b->b[2] = b->b[3] = 1; b->bcol = 0xA0A0A0; }
    if ((T("td") || T("th")) && web_flag(a, an, "nowrap")) s->ws = 2;
    if ((T("td") || T("tr")) && web_attr(a, an, "valign", v, sizeof v)) b->mid = lc(v[0]) == 'm';
    (void)par;
    #undef T
}

static void web_set_all(int a, int b, struct web_st* s, struct web_bx* x, const struct web_st* par) {
    // the font size first: the others' em depend on it
    for (int pass = 0; pass < 2; pass++)
        for (int i = a; i < b; ) {
            const char* nm = web_css_txt + i; i += (int)strlen(nm) + 1;
            const char* v = web_css_txt + i; i += (int)strlen(v) + 1;
            if ((!strcmp(nm, "font-size") || !strcmp(nm, "font")) == !pass) web_set(nm, v, s, x, par);
        }
}

// the style of a tag inside the elements of web_anc
static void web_style(const char* t, const char* a, int an, const char* cls, const char* id, struct web_st* s, struct web_bx* x) {
    const struct web_st* par = &web_anc[web_nanc - 1].st;
    *s = *par; s->ibg = -1;
    memset(x, 0, sizeof *x);
    x->cspan = x->rspan = 1;
    x->w = x->maxw = x->h = w_auto; x->bg = -1; x->bcol = -1;
    web_defaults(t, a, an, s, x, par);
    web_first = !web_anc[web_nanc - 1].kids++;
    struct web_el el = { t, cls, id, a, an, web_first };
    // the rules that fit, weakest first
    int hit[160], nh = 0;
    for (int k = -2; ; k++) {                         // the lists to look in: its id's, its tag's, the "any" list, each class's
        const char* w = id; int l;
        if (k == -2) { if (!id[0]) continue; l = (int)strlen(id); }
        else if (k == -1) { w = t; l = (int)strlen(t); }
        else if (k == 0) { w = ""; l = 0; }
        else {
            w = cls;
            for (int c = 1; ; c++) {
                while (*w == ' ') w++;
                l = 0; while (w[l] && w[l] != ' ') l++;
                if (c == k || !l) break;
                w += l;
            }
            if (!l) break;
        }
        for (int r = web_css_head[web_hash(w, l) & 511] - 1; r >= 0 && nh < 160; r = web_css[r].next - 1) {
            if (!web_css_fits(&web_css[r].p[0], &el)) continue;
            int up = web_nanc, q = 1;
            for (; q < web_css[r].n; q++) {
                const struct web_css_part* o = &web_css[r].p[q];
                do up--; while (up > 0 && !o->child && !web_css_anc(o, up));
                if (up <= 0 || (o->child && !web_css_anc(o, up))) break;
            }
            if (q < web_css[r].n) continue;
            int j = nh, dup = 0;
            for (int d = 0; d < nh; d++) dup |= hit[d] == r;   // two of its names share a list
            if (dup) continue;
            for (; j > 0 && (web_css[hit[j - 1]].spec > web_css[r].spec || (web_css[hit[j - 1]].spec == web_css[r].spec && hit[j - 1] > r)); j--) hit[j] = hit[j - 1];
            hit[j] = r; nh++;
        }
    }
    int j = 0;
    for (; j < nh && web_css[hit[j]].spec < 1000000; j++) web_set_all(web_css[hit[j]].a, web_css[hit[j]].b, s, x, par);
    static char st[2048];
    if (web_attr(a, an, "style", st, sizeof st)) {    // style="": kept in web_css_txt only for this moment
        int keep = web_css_len, p, q;
        for (int imp = 0; imp < 2; imp++) if (web_css_decls(st, (int)strlen(st), &p, &q, imp, 0)) web_set_all(p, q, s, x, par);
        web_css_len = keep;
    }
    for (; j < nh; j++) web_set_all(web_css[hit[j]].a, web_css[hit[j]].b, s, x, par);
    // what follows from it
    if (x->bcol < 0) x->bcol = 0xC8C8C8;
    int root = !strcmp(t, "body") || !strcmp(t, "html");
    if (root && x->disp == d_none) x->disp = d_block;
    if (x->disp == d_none) x->hide = 1;
    if (x->abs && (x->op0 || x->clip || (x->left != w_auto && x->left <= -900) || (x->top != w_auto && x->top <= -900) || x->h == 0)) x->hide = 1;   // off screen or waiting for the mouse
    if (x->maxh < 0 && (x->ovh || x->scr)) x->hide = 1;  // folded up
    if (x->w <= 1 && x->h <= 1 && x->ovh) x->hide = 1;   // text for screen readers only
    if (x->disp == d_iblock && x->w != w_auto && x->w > 60 && !x->flt && strcmp(t, "img") && web_is(t, (const char* const[]){ "div", "li", "section", "article", "ul", "span", 0 })) x->flt = 1;   // side by side boxes
    if (root) x->hide = 0;                            // pages that stay hidden until their scripts have run
    if (web_is_flex(web_cn)) { x->flt = 0; if (x->disp <= d_iblock) x->disp = d_block; }   // what's in a flex row or grid is a box
    if (x->flt && x->disp <= d_iblock) x->disp = d_block;
    if (x->disp == d_flex && x->dircol) x->disp = d_block;
    if (s->px < 11) s->px = 11;                       // smaller can't be read
    if (x->bg >= 0) s->bg = x->bg;
    if (x->disp <= d_iblock) s->ibg = x->bg >= 0 ? x->bg : par->ibg;
}
