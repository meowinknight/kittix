// web_layout.h - the browser's layout: the page's boxes and lines, where they go, and drawing them.
// part of wm.c (included there), after web_style.h.
//
// web_html() (wm.c) calls web_open / web_shut for every tag and web_raw for every character. that builds
// web_nd, a tree of boxes in page order; a n_text node is a stretch [a, b) of web_text that flows as lines.
// web_layout() gives every node a place and fills web_ln with the lines. all places are page pixels.
//   - '\1' in web_text is an image, a run of '\2' is a form control (8 px each), '\3' is an 8 px gap
// shortcut: no position: absolute, no row spans in heights, no horizontal scrolling. a box's height comes
// from what is in it. a box that scrolls by itself (max-height + overflow) does so with the wheel only.
#pragma once

enum { n_text, n_block, n_table, n_row, n_cell, n_flex, n_grid };
struct web_node {
    int a, b;                                         // text: [a, b) in web_text
    int par, next, kid, last, end;                    // end: the node after everything inside this one
    uint8_t type, flt, clr, align, just, mid, wrap, open, centre, keep, scr;   // scr: it, or a box around it, may scroll by itself. keep: floats inside may hang out below (<p>)
    uint8_t span, rspan;                              // a cell's
    uint8_t bw[4];
    short m[4], p[4];                                 // margins: 0x7FFF = auto
    int bg, bcol, w, maxw, hmin, grow, gap, rgap, mark;     // mark: a list item's: -1 bullet, else its number
    short ncol, track[web_gr_max], c0, cspan, r0, gspan;      // a grid's columns; and an item's place in one (gspan: rows)
    int areas; uint32_t area;                         // areas: in web_hrefs, 0 = none
    int mn, mx;                                       // narrowest and widest it can use (mx -1: not worked out yet)
    int x, y, bx, h;                                  // its place: left, top, width, height
    int maxh, full;                                   // scrolls by itself: its tallest, and how tall what's in it is (0 = it fits)
};
static struct web_node* web_nd; static int web_nd_max, web_nnd, web_cn, web_txt = -1;   // web_cn: the box open now, web_txt: the text open now
struct web_run { int a, fg, bg; uint8_t font, under, ital; };   // how web_text looks from a on
static struct web_run* web_runs; static int web_runs_max, web_nruns;
struct web_line { int p, len, x, y, w, av, mark; short h, base; };
static struct web_line* web_ln; static int web_ln_max, web_nln;
static int web_h, web_lay_w = -1;                     // the page's height; the width it was laid out for, -1: do it again
static int web_canvas = 0xFFFFFF;
static struct { uint32_t hash; int at; } web_anchors[2048]; static int web_nanchors;   // id="" and name="", for #links

// ---------------------------------------------------------------- building the boxes
static int web_font(const struct web_st* s) {
    if (s->mono) return font_wmono;
    if (s->bold) return s->px < 15 ? font_bold : s->px < 18 ? font_w16b : s->px < 22 ? font_w19b : s->px < 28 ? font_w24b : font_w30b;
    return s->px < 15 ? font_w13 : s->px < 20 ? font_w16 : font_med;
}
static int web_is_flex(int n) { return web_nd[n].type == n_flex || web_nd[n].type == n_grid; }
static int web_node_new(int type) {
    if (web_nnd >= web_nd_max) return -1;
    int n = web_nnd++, par = n ? web_cn : -1;
    struct web_node* d = &web_nd[n];
    memset(d, 0, sizeof *d);
    d->type = (uint8_t)type; d->par = par; d->next = d->kid = d->last = -1; d->mx = -1; d->end = n + 1;
    d->bg = -1; d->w = d->maxw = w_auto; d->span = d->rspan = 1;
    if (par >= 0) {
        if (web_nd[par].last >= 0) web_nd[web_nd[par].last].next = n; else web_nd[par].kid = n;
        web_nd[par].last = n;
    }
    return n;
}
static int web_last(void) { return web_tlen ? web_text[web_tlen - 1] : '\n'; }
static void web_raw(char c) {
    if (web_tlen >= web_text_max - 1) return;
    const struct web_st* s = &web_anc[web_nanc - 1].st;
    if (web_txt < 0) {
        if ((web_txt = web_node_new(n_text)) < 0) return;
        web_nd[web_txt].a = web_tlen; web_nd[web_txt].align = s->align; web_nd[web_txt].wrap = s->ws != 2;
    }
    int bg = s->ibg >= 0 ? s->ibg : s->bg, fg = s->fg, d = web_lum(fg) - web_lum(bg);
    if (d > -45 && d < 45) fg = web_lum(bg) > 120 ? 0x202020 : 0xF0F0F0;   // a colour we missed would make it unreadable
    struct web_run r = { web_tlen, fg, s->ibg, (uint8_t)web_font(s), s->under, s->ital };
    struct web_run* l = web_nruns ? &web_runs[web_nruns - 1] : 0;
    if (!l || l->fg != r.fg || l->bg != r.bg || l->font != r.font || l->under != r.under || l->ital != r.ital) {
        if (l && l->a >= web_tlen) *l = r;            // the last look never got a character
        else if (web_nruns < web_runs_max) web_runs[web_nruns++] = r;
    }
    if (s->upper && ((c >= 'a' && c <= 'z') || ((uint8_t)c >= 0xE0 && (uint8_t)c != 0xF7 && (uint8_t)c != 0xFF))) c = (char)(c - 32);
    web_text[web_tlen++] = c;
}
static void web_put(char c) {
    if (c == ' ' && (web_last() == ' ' || web_last() == '\n')) return;   // html collapses white space
    web_raw(c);
}
static void web_puts(const char* s) { while (*s) web_put(*s++); }
static void web_text_end(void) {                      // a box starts or ends: so does the text before it
    if (web_txt < 0) return;
    struct web_node* d = &web_nd[web_txt];
    web_txt = -1;
    while (web_tlen > d->a && web_text[web_tlen - 1] == ' ') web_tlen--;
    d->b = web_tlen;
    if (web_tlen == d->a) { d->b = d->a = -1; return; }   // nothing in it
    if (web_last() == '\n') d->b--;
    else if (web_tlen < web_text_max - 1) web_text[web_tlen++] = '\n';   // so words of two boxes don't touch
}
// an element's box opens inside the current one
static int web_box_open(int type, const struct web_st* s, const struct web_bx* x) {
    web_text_end();
    int n = web_node_new(type);
    if (n < 0) return -1;
    struct web_node* d = &web_nd[n];
    d->flt = x->flt; d->clr = x->clr; d->align = s->align; d->centre = s->centre; d->just = x->just; d->mid = x->mid; d->wrap = x->wrap;
    d->c0 = (short)x->c0; d->cspan = (short)x->cspan; d->r0 = (short)x->r0; d->gspan = (short)x->rspan; d->area = x->area; d->rgap = x->rgap;
    if (x->areas && type == n_grid && (d->areas = web_hstr(x->areas)) < 0) d->areas = 0;
    for (int i = 0; i < 4; i++) {
        int m = x->m[i], p = x->p[i];
        if (w_is_pct(m)) m = w_of(m, web_vw);
        if (w_is_pct(p)) p = w_of(p, web_vw);
        d->m[i] = (short)(m == w_auto ? (i & 1 ? 0x7FFF : 0) : m < 0 ? 0 : m > 200 ? 200 : m);   // shortcut: negative margins count as 0
        d->p[i] = (short)(p == w_auto || p < 0 ? 0 : p > 160 ? 160 : p);
        d->bw[i] = (uint8_t)x->b[i];
    }
    d->bg = x->bg; d->bcol = x->bcol; d->w = x->w; d->maxw = x->maxw;
    d->scr = x->scr || (d->par >= 0 && web_nd[d->par].scr);
    d->maxh = d->scr && x->maxh >= 40 && type == n_block ? x->maxh : 0;
    d->hmin = x->h != w_auto && !w_is_pct(x->h) && x->h > 0 ? (x->h > 200 ? 200 : x->h) : 0;
    d->grow = x->grow; d->gap = x->gap; d->ncol = (short)x->ncol;
    for (int i = 0; i < web_gr_max; i++) d->track[i] = (short)x->track[i];
    d->open = 1;
    web_cn = n;
    return n;
}
static void web_box_shut(int n) {
    web_text_end();
    web_nd[n].open = 0; web_nd[n].end = web_nnd;
    web_cn = web_nd[n].par;
}
static void web_gap(int px) { for (int k = (px + 3) / 8; k > 0 && px < 400; k--) web_raw('\3'); }

static void web_shut_top(void) {                      // the innermost element ends
    int i = web_nanc - 1;
    if (web_anc[i].node >= 0) web_box_shut(web_anc[i].node);
    else web_gap(web_anc[i].gap);                     // an inline element's right padding, then margin
    web_nanc--;
    if (web_anc[i].node < 0) web_gap(web_anc[i].mgap);
}
// </t>: ends the innermost t and what is still open in it
static void web_shut(const char* t) {
    static const char* const tabs[] = { "table", "td", "th", "tr", "tbody", "thead", "tfoot", "body", "html", 0 };
    if (web_deep) { web_deep--; return; }
    int i = web_nanc - 1, tab = web_is(t, tabs);
    for (; i > 0; i--) {
        if (!strcmp(web_anc[i].tag, t)) break;
        if (!tab && web_is(web_anc[i].tag, (const char* const[]){ "td", "th", "table", 0 })) return;   // a stray </div> in a cell stays in it
    }
    while (i > 0 && web_nanc > i) web_shut_top();
}
// tags html lets people leave open: <li> ends an <li>, a block ends a <p>, ...
static void web_implied(const char* t) {
    static const char* const ends_p[] = { "p", "div", "ul", "ol", "dl", "table", "h1", "h2", "h3", "h4", "h5", "h6", "pre", "blockquote", "form", "section", "article", "header",
                                          "footer", "nav", "aside", "main", "figure", "center", "hr", "fieldset", "address", "li", "dt", "dd", "tr", "td", "th", 0 };
    static const struct { const char* t; const char* ends[6]; const char* stop[4]; } rule[] = {
        { "li", { "li" }, { "ul", "ol", "menu" } }, { "dt", { "dt", "dd" }, { "dl" } }, { "dd", { "dt", "dd" }, { "dl" } },
        { "td", { "td", "th" }, { "tr", "table" } }, { "th", { "td", "th" }, { "tr", "table" } }, { "tr", { "tr" }, { "table" } },
        { "tbody", { "tbody", "thead", "tfoot" }, { "table" } }, { "tfoot", { "tbody", "thead" }, { "table" } },
    };
    if (web_is(t, ends_p)) for (int i = web_nanc - 1; i > 0; i--) {
        if (!strcmp(web_anc[i].tag, "p")) { while (web_nanc > i) web_shut_top(); break; }
        if (web_anc[i].node >= 0) break;
    }
    for (int r = 0; r < (int)(sizeof rule / sizeof rule[0]); r++) if (!strcmp(t, rule[r].t))
        for (int i = web_nanc - 1; i > 0 && !web_is(web_anc[i].tag, rule[r].stop); i--)
            if (web_is(web_anc[i].tag, rule[r].ends)) { while (web_nanc > i) web_shut_top(); break; }
}
// <t ...>, already styled
static void web_open(const char* t, const char* a, int an, const char* cls, const char* id, const struct web_st* s, struct web_bx* x) {
    static const uint8_t types[] = { [d_block] = n_block, [d_flex] = n_flex, [d_grid] = n_grid, [d_table] = n_table, [d_group] = n_block, [d_row] = n_row, [d_cell] = n_cell };
    if (web_nanc == web_anc_max) { web_deep++; return; }
    int i = web_nanc, n = -1, gap = 0, mgap = 0, in = 0;
    if (!strcmp(t, "body") || !strcmp(t, "html")) {   // its background is the whole page's
        if (x->bg >= 0) { web_canvas = x->bg; x->bg = -1; }
    }
    int group = x->disp == d_contents || (x->disp == d_group && web_nd[web_cn].type == n_table);   // rows go straight into the table
    if (x->disp >= d_block && !group) {
        n = web_box_open(types[x->disp], s, x);
        if (n >= 0) {
            char v[8];
            if (web_nd[n].type == n_cell) {
                if (web_attr(a, an, "colspan", v, sizeof v)) { int k = web_num(v); web_nd[n].span = (uint8_t)(k < 1 ? 1 : k > 60 ? 60 : k); }
                if (web_attr(a, an, "rowspan", v, sizeof v)) { int k = web_num(v); web_nd[n].rspan = (uint8_t)(k < 1 ? 1 : k > 250 ? 250 : k); }
                for (int r = web_nd[n].par; r >= 0 && web_nd[r].type == n_row; r = -1) web_nd[n].mid |= web_nd[r].mid;
            }
            web_nd[n].keep = !strcmp(t, "p");
            if (!strcmp(t, "li") && s->list) {
                int k = 0;
                for (int c = web_nd[web_nd[n].par].kid; c >= 0; c = web_nd[c].next) k++;
                web_nd[n].mark = s->list == 1 ? -1 : k;
            }
        }
    } else if (!group) {                              // inline: its padding becomes gaps in the text
        int l = x->m[3], p = x->p[3], r = x->m[1], q = x->p[1];
        if (l == w_auto || w_is_pct(l) || l < 0) l = 0;
        if (r == w_auto || w_is_pct(r) || r < 0) r = 0;
        if (w_is_pct(p) || p == w_auto) p = 0;
        if (w_is_pct(q) || q == w_auto) q = 0;
        gap = q; mgap = r; in = p;
        web_gap(l);
    }
    strcpy(web_anc[i].tag, t);
    web_anc[i].a = a; web_anc[i].an = an; web_anc[i].first = web_first; web_anc[i].kids = 0;
    strcpy(web_anc[i].cls, cls); strcpy(web_anc[i].id, id);
    web_anc[i].st = *s; web_anc[i].node = n; web_anc[i].gap = x->disp == d_table ? x->pad : gap; web_anc[i].mgap = mgap;
    web_nanc++;
    web_gap(in);                                      // inside: over its background
}
static void web_build_start(void) {
    memset(&web_anc[0], 0, sizeof web_anc[0]);
    web_anc[0].st.px = 16; web_anc[0].st.fg = 0x202122; web_anc[0].st.bg = web_canvas = 0xFFFFFF; web_anc[0].st.ibg = -1; web_anc[0].node = -1;
    web_nanc = 1; web_deep = 0;
    web_nnd = web_nruns = web_nanchors = 0; web_txt = -1; web_cn = -1;
    web_cn = web_node_new(n_block);                   // node 0: the page
}
static void web_build_end(void) {
    while (web_nanc > 1) web_shut_top();
    web_text_end();
    web_nd[0].end = web_nnd;
    web_lay_w = -1;
}

// ---------------------------------------------------------------- sizes
static int web_run_at(int p) {                        // the run that character p is in
    int lo = 0, hi = web_nruns - 1;
    while (lo < hi) { int m = (lo + hi + 1) / 2; if (web_runs[m].a <= p) lo = m; else hi = m - 1; }
    return lo;
}
static int web_img_at(int p) { int lo = 0, hi = web_nimgs - 1; while (lo < hi) { int m = (lo + hi) / 2; if (web_imgs[m].at < p) lo = m + 1; else hi = m; } return lo; }
static int web_ctl_at(int p) { int c = 0; while (c < web_nctls && (web_ctls[c].b <= p || web_ctls[c].type == f_hidden)) c++; return c < web_nctls ? c : -1; }

// an image's size on screen in a space `avail` wide. 0 = it isn't one (yet): its alt text shows
static int web_img_size(int k, int avail, int* dw, int* dh) {
    int nw = web_imgs[k].w, nh = web_imgs[k].h, w = web_imgs[k].aw, h = web_imgs[k].ah;
    if (w != w_auto) w = w_of(w, avail);
    if (h != w_auto && w_is_pct(h)) h = w_auto;
    if (web_imgs[k].state == 1 || (nw > 0 && nh > 0)) {
        if (w == w_auto && h == w_auto) { w = nw; h = nh; }
        else if (w == w_auto) w = nh ? nw * h / nh : h;
        else if (h == w_auto) h = nw ? nh * w / nw : w;
    }
    if (web_imgs[k].state == 2 || w == w_auto || h == w_auto || w <= 0 || h <= 0) {
        const char* alt = web_hrefs + web_imgs[k].alt;
        *dw = web_imgs[k].state == 2 && !alt[0] ? 0 : gfx_text_w(alt); *dh = *dw ? 18 : 0;
        if (*dw > avail) *dw = avail;
        return 0;
    }
    if (avail > web_imgs[k].mw) avail = web_imgs[k].mw;   // css max-width
    if (avail < 1) avail = 1;
    if (w > avail) { h = web_part(h, avail, w); w = avail; }
    if (h > 4000) h = 4000;
    *dw = w; *dh = h < 1 ? 1 : h;
    return 1;
}

// character p: its width in 1/64 px, and how far it reaches above and below the line. *n: how many it stands for
static int web_char(int p, int b, int font, int avail, int* asc, int* desc, int* n) {
    char c = web_text[p];
    *n = 1;
    if (c == '\1') {
        int w, h, k = web_img_at(p);
        int im = web_img_size(k, avail, &w, &h);
        *asc = im ? h : h ? 14 : 0; *desc = im ? 3 : h ? 4 : 0;
        return w * 64;
    }
    if (c == '\2') { while (p + *n < b && web_text[p + *n] == '\2') ++*n; *asc = 18; *desc = 8; return (*n * 8 > avail ? avail : *n * 8) * 64; }
    *asc = gfx_font_base(font); *desc = gfx_font_h(font) - *asc;
    return c == '\3' ? 8 * 64 : gfx_adv(font, (uint8_t)c);
}

static int web_pads(const struct web_node* d) { return d->p[1] + d->p[3] + d->bw[1] + d->bw[3]; }
static int web_side(int m) { return m == 0x7FFF ? 0 : m; }

static void web_measure(int n);
enum { web_cols_max = 64 };
// a table's columns: the narrowest and widest each can use, and what their cells ask for (px or percent). how many
__attribute__((noinline)) static int web_tcols(int n, int* mn, int* mx, int* want) {
    int ncol = 0; uint8_t busy[web_cols_max];
    for (int i = 0; i < web_cols_max; i++) { mn[i] = mx[i] = 0; want[i] = w_auto; busy[i] = 0; }
    for (int pass = 0; pass < 2; pass++) {            // cells of one column, then the wider ones
        memset(busy, 0, sizeof busy);
        for (int r = web_nd[n].kid; r >= 0; r = web_nd[r].next) {
            if (web_nd[r].type != n_row) continue;
            int c = 0;
            for (int k = web_nd[r].kid; k >= 0; k = web_nd[k].next) {
                struct web_node* d = &web_nd[k];
                if (d->type == n_text && d->a < 0) continue;
                while (c < web_cols_max && busy[c]) c++;
                if (c + d->span > web_cols_max) break;
                web_measure(k);
                if (d->rspan > 1) for (int i = 0; i < d->span; i++) busy[c + i] = d->rspan;
                if (!pass && d->span == 1) {
                    if (d->mn > mn[c]) mn[c] = d->mn;
                    if (d->mx > mx[c]) mx[c] = d->mx;
                    if (d->w != w_auto && (want[c] == w_auto || d->w > want[c])) want[c] = d->w;
                } else if (pass && d->span > 1) {
                    int a = 0, b = 0;
                    for (int i = 0; i < d->span; i++) { a += mn[c + i]; b += mx[c + i]; }
                    for (int i = 0; i < d->span; i++) {
                        if (d->mn > a) mn[c + i] += (d->mn - a) / d->span;
                        if (d->mx > b) mx[c + i] += b ? web_part(d->mx - b, mx[c + i], b) : (d->mx - b) / d->span;
                        if (mx[c + i] < mn[c + i]) mx[c + i] = mn[c + i];
                    }
                }
                c += d->span;
                if (c > ncol) ncol = c;
            }
            for (int i = 0; i < web_cols_max; i++) if (busy[i]) busy[i]--;
        }
    }
    return ncol;
}
__attribute__((noinline)) static void web_measure_table(int n, int* a, int* b) {
    int mn[web_cols_max], mx[web_cols_max], want[web_cols_max], c = web_tcols(n, mn, mx, want);
    *a = *b = 0;
    for (int i = 0; i < c; i++) {
        if (want[i] != w_auto && !w_is_pct(want[i]) && want[i] > mn[i]) mx[i] = want[i];
        *a += mn[i]; *b += mx[i];
    }
    for (int k = web_nd[n].kid; k >= 0; k = web_nd[k].next) if (web_nd[k].type != n_row) { web_measure(k); if (web_nd[k].mn > *a) *a = web_nd[k].mn; }
    if (*b < *a) *b = *a;
}
static void web_measure(int n) {                      // fills in mn and mx
    struct web_node* d = &web_nd[n];
    if (d->mx >= 0) return;
    int mn = 0, mx = 0;
    if (d->type == n_text) {
        int line = 0, word = 0;
        if (d->a >= 0 && web_nruns) for (int p = d->a, r = web_run_at(p), k; p < d->b; p += k) {
            while (r + 1 < web_nruns && web_runs[r + 1].a <= p) r++;
            int as, ds, w = web_char(p, d->b, web_runs[r].font, web_vw - 16, &as, &ds, &k);
            char c = web_text[p];
            if (c == '\n') { if (line > mx) mx = line; line = word = 0; continue; }
            line += w;
            if (d->wrap && (c == ' ' || c == '\3')) word = 0; else word += w;
            if (c == '\1' && d->wrap) word = w > 120 * 64 ? 120 * 64 : w;   // an image can shrink
            if (word > mn) mn = word;
        }
        if (line > mx) mx = line;
        mn = (mn + 63) / 64 + 1; mx = (mx + 63) / 64 + 1;
    } else {
        if (d->type == n_table) web_measure_table(n, &mn, &mx);
        else for (int k = d->kid, i = 0; k >= 0; k = web_nd[k].next) {
            struct web_node* c = &web_nd[k];
            if (c->type == n_text && c->a < 0) continue;
            web_measure(k);
            int m = web_side(c->m[1]) + web_side(c->m[3]), side = d->type == n_flex || d->type == n_row || c->flt;
            if (side) { mx += c->mx + m + (i++ ? d->gap : 0); if (d->type == n_flex && !d->wrap) mn += c->mn + m; else if (c->mn + m > mn) mn = c->mn + m; }
            else { if (c->mx + m > mx) mx = c->mx + m; if (c->mn + m > mn) mn = c->mn + m; }
        }
        mn += web_pads(d); mx += web_pads(d);
        if (d->w != w_auto && !w_is_pct(d->w) && d->type != n_cell) { if (d->type != n_table || d->w > mn) { mx = d->w; if (mn > mx || mx <= 400) mn = mx; } }
        if (d->maxw != w_auto && !w_is_pct(d->maxw) && mx > d->maxw) { mx = d->maxw; if (mn > mx) mn = mx; }
    }
    if (mn > mx) mx = mn;
    d->mn = mn; d->mx = mx;
}

// ---------------------------------------------------------------- places
static struct { int x0, x1, y0, y1, side; } web_fl[128]; static int web_nfl, web_fl0;   // floats around here: [web_fl0, web_nfl)
static int web_mb;                                    // the bottom margin that sticks out of the box just placed
static int web_mark;                                  // a list marker waiting for its first line

// the free space at height y between l and r. returns where the nearest float beside it ends (0 = none)
static int web_free(int y, int* l, int* r) {
    int end = 0;
    for (int i = web_fl0; i < web_nfl; i++) {
        if (y < web_fl[i].y0 || y >= web_fl[i].y1 || web_fl[i].x1 <= *l || web_fl[i].x0 >= *r) continue;
        if (web_fl[i].side == 1) *l = web_fl[i].x1; else *r = web_fl[i].x0;
        if (!end || web_fl[i].y1 < end) end = web_fl[i].y1;
    }
    return end;
}
static int web_below(int from) { int y = 0; for (int i = from; i < web_nfl; i++) if (web_fl[i].y1 > y) y = web_fl[i].y1; return y; }

static int web_lay_text(int n, int x, int y, int w) {   // wraps a text node; returns where it ends
    struct web_node* d = &web_nd[n];
    int p = d->a, b = d->b, r = web_nruns ? web_run_at(p) : 0, end;
    if (p < 0 || !web_nruns) return y;
    int pre = web_runs[r].font == font_wmono;         // keeps its leading spaces
    do {
        if (!pre) while (p < b && web_text[p] == ' ') p++;
        int l = x, rt = x + w;
        while ((end = web_free(y, &l, &rt)) && rt - l < (w < 90 ? w : 90)) { y = end; l = x; rt = x + w; }
        int avail = (rt - l) * 64, wd = 0, as = 0, ds = 0, e = p, k;
        int be = -1, bw = 0, ba = 0, bd = 0;          // the last place it can break
        for (; e < b && web_text[e] != '\n'; e += k) {
            while (r + 1 < web_nruns && web_runs[r + 1].a <= e) r++;
            while (r && web_runs[r].a > e) r--;
            char c = web_text[e];
            int ca, cd, cw = web_char(e, b, web_runs[r].font, rt - l, &ca, &cd, &k);
            if ((c == '\1' || c == '\2') && e > p) { be = e; bw = wd; ba = as; bd = ds; }
            if (wd + cw > avail && e > p && c != ' ') {
                if (be > p) { e = be; wd = bw; as = ba; ds = bd; }
                break;
            }
            if (c == ' ' || c == '\3') { be = e + k; bw = wd; ba = as; bd = ds; }
            wd += cw;
            if (ca > as) as = ca;
            if (cd > ds) ds = cd;
            if (c == '\1' || c == '\2' || (c == '-' && e > p)) { be = e + k; bw = wd; ba = as; bd = ds; }
        }
        if (!as) { as = 15; ds = 5; }
        int text = as <= 40 ? 3 : 0, lw = (wd + 63) / 64, over = rt - l - lw;   // a bit of air between lines
        if (over < 0) over = 0;
        if (web_nln < web_ln_max) {
            struct web_line* o = &web_ln[web_nln++];
            o->p = p; o->len = e - p; o->x = l + (d->align == 1 ? over / 2 : d->align == 2 ? over : 0); o->y = y; o->w = lw; o->av = rt - l;
            o->h = (short)(as + ds + text); o->base = (short)(as + text / 2); o->mark = web_mark;
            web_mark = 0;
        }
        y += as + ds + text;
        p = e;
        if (p < b && web_text[p] == '\n') p++;
        else if (p >= b) break;
    } while (p <= b);
    return y;
}

static int web_lay(int n, int x, int y, int w);
static struct { int node, y; } web_sc[16]; static int web_nsc;   // how far the boxes that scroll by themselves are
// what's in such a box moves up by how far it's scrolled, and what's outside moves off the page
static void web_lay_clip(int n, int l0) {
    struct web_node* d = &web_nd[n];
    int s = 0, top = d->y, bot = d->y + d->maxh;
    d->full = 0;
    if (d->h <= d->maxh) return;
    d->full = d->h; d->h = d->maxh;
    for (int i = 0; i < web_nsc; i++) if (web_sc[i].node == n) {
        if (web_sc[i].y > d->full - d->h) web_sc[i].y = d->full - d->h;
        s = web_sc[i].y;
    }
    for (int i = n + 1; i < d->end; i++) {
        struct web_node* k = &web_nd[i];
        k->y -= s;
        if (k->y < top) { k->h -= top - k->y; k->y = top; }
        if (k->y + k->h > bot) k->h = bot - k->y;
        if (k->h <= 0) { k->x = -30000; k->y = top; k->h = 0; }
    }
    for (int i = l0; i < web_nln; i++) {
        struct web_line* l = &web_ln[i];
        l->y -= s;
        if (l->y < top || l->y + l->h > bot) { l->x = -30000; l->y = l->y < top ? top : bot - 1; }   // whole lines only
    }
}
static void web_shift(int n, int l0, int l1, int dy) {   // moves a placed node and its lines down
    if (dy <= 0) return;
    for (int i = n; i < web_nd[n].end; i++) web_nd[i].y += dy;
    for (int i = l0; i < l1; i++) web_ln[i].y += dy;
}

__attribute__((noinline)) static int web_lay_table(int n, int x, int y, int w) {
    int mn[web_cols_max], mx[web_cols_max], want[web_cols_max], cw[web_cols_max], till[web_cols_max];
    int nc = web_tcols(n, mn, mx, want), a = 0, b = 0, left = w;
    for (int i = 0; i < nc; i++) {
        till[i] = 0;
        if (want[i] != w_auto) { int t = w_of(want[i], w); if (w_is_pct(want[i]) && t > w) t = w; mx[i] = t > mn[i] ? t : mn[i]; }
        a += mn[i]; b += mx[i];
    }
    for (int i = 0; i < nc; i++) {
        if (a >= w) cw[i] = a ? mn[i] * w / a : 0;    // can't fit: everything a bit too narrow
        else if (b > w) cw[i] = mn[i] + web_part(mx[i] - mn[i], w - a, b - a);
        else cw[i] = mx[i];
        left -= cw[i];
    }
    if (left > 0 && b <= w) {                         // room to spare: for the columns that didn't ask for a width
        int f = 0; for (int i = 0; i < nc; i++) if (want[i] == w_auto) f += mx[i];
        for (int i = 0; i < nc; i++) if (f ? want[i] == w_auto : b) cw[i] += web_part(left, mx[i], f ? f : b);
    }
    for (int k = web_nd[n].kid; k >= 0; k = web_nd[k].next) if (web_nd[k].type != n_row) { y += web_lay(k, x, y, w); }   // the caption
    int low = y;
    for (int r = web_nd[n].kid; r >= 0; r = web_nd[r].next) {
        struct web_node* row = &web_nd[r];
        if (row->type != n_row) continue;
        int c = 0, cx = x, h = row->hmin, l0 = web_nln;
        for (int k = row->kid; k >= 0; k = web_nd[k].next) {
            struct web_node* d = &web_nd[k];
            if (d->type == n_text && d->a < 0) continue;
            while (c < nc && till[c] > 0) cx += cw[c++];
            if (c + d->span > nc) break;
            int ww = 0; for (int i = 0; i < d->span; i++) ww += cw[c + i];
            web_mb = 0;
            d->h = web_lay(k, cx, y, ww);
            d->grow = web_nln;                        // where its lines end, for the moves below
            if (d->rspan > 1) { for (int i = 0; i < d->span; i++) till[c + i] = d->rspan; if (y + d->h > low) low = y + d->h; }
            else if (d->h > h) h = d->h;
            cx += ww; c += d->span;
        }
        for (int k = row->kid; k >= 0; k = web_nd[k].next) {
            struct web_node* d = &web_nd[k];
            if (d->type == n_text || d->rspan > 1) continue;
            if (d->mid && d->grow > l0 && d->h < h) { web_shift(k, l0, d->grow, (h - d->h) / 2); d->y = y; }
            if (d->grow > l0) l0 = d->grow;
            d->grow = 0;
            d->h = h;
        }
        row->x = x; row->y = y; row->bx = w; row->h = h;
        for (int i = 0; i < nc; i++) if (till[i]) till[i]--;
        y += h;
    }
    return y > low ? y : low;
}

// a grid: every item gets a row and a column (by its area's name, its grid-column, or the next free one).
// -1 = no columns to speak of: the caller stacks them
enum { web_gr_rows = 12, web_gr_items = 150 };        // rows: of named areas
__attribute__((noinline)) static int web_lay_grid(int n, int x, int y, int w) {
    struct web_node* d = &web_nd[n];
    uint32_t map[web_gr_rows][web_gr_max];
    int nr = 0, nc = d->ncol, gap = d->gap, spans = 0, nk = 0;
    if (d->areas) {
        int ac = 0;
        for (const char* p = web_hrefs + d->areas; *p && nr < web_gr_rows; nr++) {   // "a b" "c d"
            while (*p && *p != '"' && *p != '\'') p++;
            if (!*p) break;
            char q = *p++; int c = 0;
            while (*p && *p != q) {
                int l = 0; while (p[l] && p[l] != q && p[l] != ' ') l++;
                if (l && c < web_gr_max) map[nr][c++] = web_hash(p, l);
                p += l ? l : 1;
            }
            if (*p) p++;
            while (c < web_gr_max) map[nr][c++] = 0;
            for (c = web_gr_max; c && !map[nr][c - 1]; ) c--;
            if (c > ac) ac = c;
        }
        if (nc < ac) { if (nc < 0) nc = 0; for (int i = nc; i < ac; i++) d->track[i] = 0; nc = ac; }
    }
    if (!nc) return -1;
    struct { short k, r, c, rs, cs; int l0, l1; } it[web_gr_items];
    for (int k = d->kid; k >= 0; k = web_nd[k].next) {
        if (web_nd[k].type == n_text && web_nd[k].a < 0) continue;
        if (nk == web_gr_items || k - n > 32000) return -1;
        spans |= web_nd[k].cspan > 1 || web_nd[k].c0 > 1;
        it[nk++].k = (short)(k - n);
    }
    int tw[web_gr_max], mn[web_gr_max], fill = nc < 0;
    if (fill) { nc = (w + gap) / (d->track[0] + gap); nc = nc < 1 ? 1 : nc > web_gr_max ? web_gr_max : nc; }
    for (int i = 0; i < nc; i++) tw[i] = fill ? -1 : d->track[i];
    if (!spans && !d->areas) while (nc > 1 && (w - gap * (nc - 1)) / nc < 90 && tw[nc - 1] < 0) nc--;   // no room for that many
    // places
    int rh[web_gr_items + 130];                       // row heights
    int r = 0, c = 0, rows = 0;
    for (int i = 0; i < nk; i++) {
        struct web_node* e = &web_nd[n + it[i].k];
        int r0 = -1, c0 = 0, r1 = 0, c1 = 0;
        if (e->area) for (int a = 0; a < nr; a++) for (int b = 0; b < nc; b++) if (map[a][b] == e->area) { if (r0 < 0) { r0 = a; c0 = b; } r1 = a; if (b > c1) c1 = b; }
        if (r0 >= 0) { it[i].r = (short)r0; it[i].c = (short)c0; it[i].rs = (short)(r1 - r0 + 1); it[i].cs = (short)(c1 >= c0 ? c1 - c0 + 1 : 1); }
        else {
            if (d->areas && r < nr) { r = nr; c = 0; }   // no such area: after the named ones
            int at = e->c0 > nc ? nc : e->c0, gs = e->gspan < 1 ? 1 : e->gspan, sp = e->cspan < 0 ? nc - (at ? at - 1 : 0) : e->cspan > nc ? nc : e->cspan < 1 ? 1 : e->cspan;
            if (e->r0) { r = e->r0 - 1; c = 0; }      // asks for a row
            if (at) { if (at - 1 < c) r++; c = at - 1; if (c + sp > nc) sp = nc - c; }
            if (c + sp > nc) { r++; c = 0; }
            it[i].r = (short)r; it[i].c = (short)c; it[i].rs = (short)gs; it[i].cs = (short)sp;
            c += sp;
        }
        if (it[i].r + it[i].rs > rows) rows = it[i].r + it[i].rs;
    }
    // column widths: fixed ones, then the automatic ones (by what's in them), then what's left for 1fr and friends
    int fix = gap * (nc - 1), fr = 0, autos = 0, am = 0, ax = 0;
    for (int i = 0; i < nc; i++) {
        mn[i] = 0;
        if (tw[i] > 0) { fix += tw[i]; continue; }
        if (tw[i] < 0) { fr -= tw[i]; continue; }
        for (int k = 0; k < nk; k++) if (it[k].c == i && it[k].cs == 1) {
            struct web_node* e = &web_nd[n + it[k].k];
            web_measure(n + it[k].k);
            int m = web_side(e->m[1]) + web_side(e->m[3]);
            if (e->mn + m > mn[i]) mn[i] = e->mn + m;
            if (e->mx + m > tw[i]) tw[i] = e->mx + m;
        }
        if (tw[i]) autos++;
        am += mn[i]; ax += tw[i];
        tw[i] = -100000 - tw[i];                      // marked: still to decide
    }
    int room = w - fix;
    if (room < 60 && (fr || autos)) return -1;
    for (int i = 0; i < nc; i++) if (tw[i] <= -100000) {
        int mx = -100000 - tw[i];
        if (ax > room) mx = am >= room ? web_part(mn[i], room, am ? am : 1) : mn[i] + web_part(mx - mn[i], room - am, ax - am);
        else if (!fr && mx) mx += (room - ax) / autos;
        tw[i] = mx;
    }
    room -= ax > room ? room : ax;
    for (int i = 0; i < nc; i++) if (tw[i] < 0) tw[i] = room * -tw[i] / fr;
    for (int i = 0; i < rows; i++) rh[i] = 0;
    for (int pass = 0; pass < 2; pass++) for (int i = 0; i < nk; i++) {   // lays them all at the top, then moves them down to their row
        struct web_node* e = &web_nd[n + it[i].k];
        if (!pass) {
            int ix = x, iw = gap * (it[i].cs - 1), h;
            for (int b = 0; b < it[i].c; b++) ix += tw[b] + gap;
            for (int b = it[i].c; b < it[i].c + it[i].cs; b++) iw += tw[b];
            iw -= web_side(e->m[1]) + web_side(e->m[3]);
            if (e->maxw != w_auto && iw > w_of(e->maxw, iw)) iw = w_of(e->maxw, iw);
            if (iw < 1) iw = 1;
            it[i].l0 = web_nln; web_mb = 0;
            h = web_lay(n + it[i].k, ix + web_side(e->m[3]), y + e->m[0], iw);
            h += e->m[0] + (web_mb > e->m[2] ? web_mb : e->m[2]);
            it[i].l1 = web_nln;
            e->grow = h;
            if (it[i].rs == 1 && h > rh[it[i].r]) rh[it[i].r] = h;
        } else if (it[i].rs > 1) {                    // over several rows: the last one takes what's missing
            int h = 0;
            for (int a = it[i].r; a < it[i].r + it[i].rs; a++) h += rh[a];
            if (e->grow > h) rh[it[i].r + it[i].rs - 1] += e->grow - h;
        }
    }
    int end = y;
    for (int a = 0; a < rows; a++) { int h = rh[a]; rh[a] = end - y; end += h + (h && a + 1 < rows ? d->rgap : 0); }
    for (int i = 0; i < nk; i++) {
        struct web_node* e = &web_nd[n + it[i].k];
        web_shift(n + it[i].k, it[i].l0, it[i].l1, rh[it[i].r]);
        if (e->type != n_text && (e->bg >= 0 || e->bw[0]) && it[i].rs == 1) {   // cards in a row: equally tall
            int to = it[i].r + 1 < rows ? rh[it[i].r + 1] - d->rgap : end - y, h = to - rh[it[i].r] - e->m[0] - e->m[2];
            if (h > e->h) e->h = h;
        }
        e->grow = 0;
    }
    return end;
}

// flex rows: children side by side, in as many rows as it takes
__attribute__((noinline)) static int web_lay_flex(int n, int x, int y, int w) {
    struct web_node* d = &web_nd[n];
    short kid[100], wd[100];                          // kid: how far after n
    int nk = 0, gap = d->gap;
    for (int k = d->kid; k >= 0; k = web_nd[k].next) {
        if (web_nd[k].type == n_text && web_nd[k].a < 0) continue;
        if (nk == 100 || k - n > 32000) return -1;    // too many: the caller stacks them
        kid[nk++] = (short)(k - n);
    }
    for (int i = 0; i < nk; ) {
        int j = i, sum = 0, grow = 0, small = 0;
        for (; j < nk; j++) {                     // how many fit in this row
            struct web_node* c = &web_nd[n + kid[j]];
            web_measure(n + kid[j]);
            int m = web_side(c->m[1]) + web_side(c->m[3]), b = c->w != w_auto ? w_of(c->w, w) : c->mx;
            if (b > w - m) b = w - m;
            if (b < 1) b = 1;
            if (j > i && d->wrap && sum + gap + b + m > w) break;
            wd[j] = (short)b; sum += b + m + (j > i ? gap : 0); grow += c->grow; small += (c->mn < b ? c->mn : b) + m + (j > i ? gap : 0);
        }
        if (sum > w && small > w && !d->wrap) { d->wrap = 1; continue; }   // would spill over: wrap it anyway
        if (sum > w) {
            int give = sum - small;
            for (int k = i; k < j && give > 0; k++) { int mnw = web_nd[n + kid[k]].mn; if (mnw < wd[k]) wd[k] -= (short)(web_part(wd[k] - mnw, sum - w, give)); }
            sum = w;
        } else if (grow) {
            int over = w - sum, even = 1;         // flex: 1 on all of them: the same width each
            for (int k = i; k < j; k++) { struct web_node* c = &web_nd[n + kid[k]]; even &= c->grow > 0 && c->mn <= (w - gap * (j - i - 1)) / (j - i); }
            for (int k = i; k < j; k++) {
                struct web_node* c = &web_nd[n + kid[k]];
                if (even) wd[k] = (short)((w - gap * (j - i - 1)) * c->grow / grow - web_side(c->m[1]) - web_side(c->m[3]));
                else wd[k] += (short)(over * c->grow / grow);
                if (wd[k] < 1) wd[k] = 1;
            }
            sum = w;
        }
        int over = w - sum, cx = x + (d->just == 1 ? over / 2 : d->just == 2 ? over : 0), h = 0, l0 = web_nln;
        int between = d->just == 3 && j - i > 1 ? over / (j - i - 1) : 0;
        int ends[100];
        for (int k = i; k < j; k++) {
            struct web_node* c = &web_nd[n + kid[k]];
            if (c->m[3] == 0x7FFF && over > 0 && !between && !d->just) { cx += c->m[1] == 0x7FFF ? over / 2 : over; over = 0; }   // margin-left: auto pushes it right
            web_mb = 0;
            int ch = web_lay(n + kid[k], cx + web_side(c->m[3]), y + c->m[0], wd[k]) + c->m[0] + (web_mb > c->m[2] ? web_mb : c->m[2]);
            ends[k] = web_nln;
            c->h = c->type == n_text ? ch : c->h;
            if (ch > h) h = ch;
            cx += wd[k] + web_side(c->m[1]) + web_side(c->m[3]) + gap + between;
        }
        for (int k = i; k < j; k++) {
            struct web_node* c = &web_nd[n + kid[k]];
            if (d->mid) web_shift(n + kid[k], l0, ends[k], (h - c->h) / 2 - c->m[0]);
            else if (c->bg >= 0 || c->bw[0]) c->h = h - c->m[0] - c->m[2];   // cards in a row: equally tall
            l0 = ends[k];
        }
        y += h + (j < nk ? d->rgap : 0);
        i = j;
    }
    return y;
}

static int web_top(int n) {                           // the top margin, its own or its first child's
    struct web_node* d = &web_nd[n];
    int m = d->m[0];
    if (d->type == n_block && !d->p[0] && !d->bw[0]) {
        int k = d->kid;
        while (k >= 0 && web_nd[k].type == n_text && web_nd[k].a < 0) k = web_nd[k].next;
        if (k >= 0 && web_nd[k].type != n_text && !web_nd[k].flt) { int t = web_top(k); if (t > m) m = t; }
    }
    return m;
}

// places node n with its left top corner at x, y and w wide. returns its height; web_mb: the margin left over below
static int web_lay(int n, int x, int y, int w) {
    struct web_node* d = &web_nd[n];
    d->x = x; d->y = y; d->bx = w;
    if (d->type == n_text) { web_mb = 0; d->h = web_lay_text(n, x, y, w) - y; return d->h; }
    int ix = x + d->p[3] + d->bw[3], iw = w - web_pads(d), cy = y + d->p[0] + d->bw[0], gap = 0, first = 1, l0 = web_nln;
    if (iw < 1) iw = 1;
    int own = d->type != n_block || d->flt || d->maxh, fl0 = web_fl0, nfl = web_nfl;   // own: floats outside don't matter in here
    if (own) web_fl0 = web_nfl;
    if (d->mark) web_mark = d->mark;
    static int nest;                                  // tables, grids and flex rows inside each other: each takes some stack
    int done = -1;
    if (++nest > 40) {}
    else if (d->type == n_table) done = web_lay_table(n, ix, cy, iw);
    else if (d->type == n_flex) done = web_lay_flex(n, ix, cy, iw);
    else if (d->type == n_grid) done = web_lay_grid(n, ix, cy, iw);
    if (d->type == n_block) nest--;                   // plain boxes don't count
    if (done >= 0) cy = done;
    else for (int k = d->kid; k >= 0; k = web_nd[k].next) {
        struct web_node* c = &web_nd[k];
        if (c->type == n_text) {
            if (c->a < 0) continue;
            cy = web_lay_text(k, ix, cy + gap, iw); gap = 0; first = 0;
            c->x = ix; c->y = cy; c->bx = iw;
            continue;
        }
        int ml = web_side(c->m[3]), mr = web_side(c->m[1]), cw = iw - ml - mr;
        if (c->flt) {
            web_measure(k);
            int fw = c->w != w_auto ? w_of(c->w, iw) : c->mx;
            if (c->maxw != w_auto && fw > w_of(c->maxw, iw)) fw = w_of(c->maxw, iw);
            if (c->type == n_table && fw < c->mn) fw = c->mn;   // a table grows to what's in it
            if (fw > cw) fw = cw;
            if (fw < 1) fw = 1;
            int fy = cy + gap, l, r, e;
            if (c->clr && web_below(web_fl0) > fy) fy = web_below(web_fl0);
            for (;;) { l = ix; r = ix + iw; e = web_free(fy, &l, &r); if (!e || r - l >= fw + ml + mr) break; fy = e; }
            int fx = c->flt == 1 ? l + ml : r - mr - fw;
            int h = web_lay(k, fx, fy + c->m[0], fw) + c->m[0] + c->m[2];
            if (web_nfl < 128) { web_fl[web_nfl].x0 = fx - ml; web_fl[web_nfl].x1 = fx + fw + mr; web_fl[web_nfl].y0 = fy; web_fl[web_nfl].y1 = fy + h; web_fl[web_nfl++].side = c->flt; }
            continue;
        }
        int t = web_top(k);
        if (!first || d->p[0] || d->bw[0] || own || !n) cy += t > gap ? t : gap;   // margins overlap; the first one sticks out of the top
        gap = 0; first = 0;
        if (c->clr && web_below(web_fl0) > cy) cy = web_below(web_fl0);
        int cx = ix + ml, tab = c->type == n_table, aut = c->m[1] == 0x7FFF || c->m[3] == 0x7FFF;
        if (tab || c->type == n_flex || c->type == n_grid || c->bg >= 0) {   // these don't wrap around a float: they go beside it
            int l = cx, r = cx + cw, e;
            web_measure(k);
            while ((e = web_free(cy, &l, &r)) && r - l < (c->mn < cw ? c->mn : cw)) { cy = e; l = cx; r = cx + cw; }
            cx = l; cw = r - l;
        }
        int full = cw;
        if (c->w != w_auto) { int v = w_of(c->w, cw); if (v < cw && v > 0) cw = v; }
        else if (tab) { web_measure(k); if (c->mx < cw) cw = c->mx; }
        if (tab && cw < c->mn) cw = c->mn < full ? c->mn : full;
        if (c->maxw != w_auto) { int v = w_of(c->maxw, full); if (v > 0 && v < cw) cw = v; }
        if (cw < full && (aut || c->centre)) cx += c->m[1] == 0x7FFF && c->m[3] != 0x7FFF && !c->centre ? 0 : c->m[3] == 0x7FFF && c->m[1] != 0x7FFF ? full - cw : (full - cw) / 2;
        cy += web_lay(k, cx, cy, cw);
        gap = web_mb > c->m[2] ? web_mb : c->m[2];
    }
    if (!d->keep || own) { int fb = web_below(nfl); if (fb > cy) { cy = fb; gap = 0; } web_nfl = nfl; }   // as tall as the floats in it
    web_fl0 = fl0;
    int foot = d->p[2] + d->bw[2];
    if (foot || own || !n) { cy += gap + foot; gap = 0; }
    web_mb = gap;
    d->h = cy - y;
    if (d->h < d->hmin && (d->kid < 0 || d->bg >= 0)) d->h = d->hmin;
    if (d->maxh) web_lay_clip(n, l0);
    if (d->mark) web_mark = 0;
    if (d->type != n_block) nest--;
    return d->h;
}

static int web_view_h(const struct Win* w) { int h = cl_h(w) - web_bar_h - web_status_h; return h < 40 ? 40 : h; }
static int web_view_w(const struct Win* w) { int v = cl_w(w) - web_sb_w; return v < 100 ? 100 : v; }
static void web_layout(const struct Win* w) {
    int vw = web_view_w(w);
    if (vw == web_lay_w || !web_nnd) return;
    web_lay_w = vw; web_vw = vw;
    for (int i = 0; i < web_nnd; i++) web_nd[i].mx = -1;
    web_nln = web_nfl = web_fl0 = web_mark = web_mb = 0;
    web_h = web_lay(0, 0, 0, vw) + 12;
}
static void web_clamp(const struct Win* w) {
    web_layout(w);
    int max = web_h - web_view_h(w);
    if (web_scroll > max) web_scroll = max;
    if (web_scroll < 0) web_scroll = 0;
}
// the box that scrolls by itself under page position x, y moves by dy. 0 = there is none, or it's at its end
static int web_scroll_box(int x, int y, int dy) {
    int n = -1, i = 0;
    for (int k = 1; k < web_nnd; k++) { const struct web_node* d = &web_nd[k]; if (d->maxh && d->full && x >= d->x && x < d->x + d->bx && y >= d->y && y < d->y + d->h) n = k; }
    if (n < 0) return 0;
    while (i < web_nsc && web_sc[i].node != n) i++;
    if (i == 16) return 0;
    if (i == web_nsc) { web_sc[i].node = n; web_sc[i].y = 0; web_nsc++; }
    int to = web_sc[i].y + dy, max = web_nd[n].full - web_nd[n].h;
    if (to > max) to = max;
    if (to < 0) to = 0;
    if (to == web_sc[i].y) return 0;
    web_sc[i].y = to;
    web_lay_w = -1;
    return 1;
}
static int web_y_of(int p) {                          // where character p is
    int y = 0, at = -1;
    for (int i = 0; i < web_nln; i++) if (web_ln[i].p <= p && web_ln[i].p > at) { at = web_ln[i].p; y = web_ln[i].y; }
    return y;
}

// the character under page position x, y; -1 = none
static int web_hit(int x, int y) {
    for (int i = 0; i < web_nln; i++) {
        const struct web_line* l = &web_ln[i];
        if (y < l->y || y >= l->y + l->h || x < l->x || x >= l->x + l->w) continue;
        int pen = l->x * 64, r = web_run_at(l->p);
        for (int p = l->p, k; p < l->p + l->len; p += k) {
            while (r + 1 < web_nruns && web_runs[r + 1].a <= p) r++;
            int as, ds;
            pen += web_char(p, l->p + l->len, web_runs[r].font, l->av, &as, &ds, &k);
            if (pen > x * 64) return p;
        }
    }
    return -1;
}
// the place in the text nearest to page position x, y, between two characters (for selecting)
static int web_near(int x, int y) {
    const struct web_line* l = 0;
    for (int i = 0, best = 0x7FFFFFFF; i < web_nln; i++) {
        const struct web_line* c = &web_ln[i];
        int dy = y < c->y ? c->y - y : y >= c->y + c->h ? y - c->y - c->h + 1 : 0, dx = x < c->x ? c->x - x : x > c->x + c->w ? x - c->x - c->w : 0;
        if (dy * 16 + dx < best) { best = dy * 16 + dx; l = c; }   // the line it is level with, before one that is above or below
    }
    if (!l) return 0;
    int pen = l->x * 64, r = web_run_at(l->p), p = l->p;
    for (int k; p < l->p + l->len; p += k) {
        while (r + 1 < web_nruns && web_runs[r + 1].a <= p) r++;
        int as, ds, w = web_char(p, l->p + l->len, web_runs[r].font, l->av, &as, &ds, &k);
        if (pen + w / 2 > x * 64) return p;
        pen += w;
    }
    return p;
}
static int web_link_at(int o) { for (int i = 0; i < web_nlinks; i++) if (o >= web_links[i].a && o < web_links[i].b) return i; return -1; }

// ---------------------------------------------------------------- drawing
static int web_pop = -1, web_pop_top, web_pop_x, web_pop_y, web_pop_w;   // an open dropdown: its control, first option shown, place
enum { web_pop_rows = 12, web_pop_rh = 20 };

static void web_rbox(int x, int y, int w, int h, int r, uint32_t fill, uint32_t line) {   // a rounded box with an outline
    gfx_rrect16(x * 16, y * 16, w * 16, h * 16, r * 16, line, line, 256, 16);
    gfx_rrect16(x * 16 + 16, y * 16 + 16, w * 16 - 32, h * 16 - 32, r * 16 - 16, fill, fill, 256, 16);
}
static void web_draw_ctl(int c, int x, int y, int wpx) {   // 24 px tall
    int t = web_ctls[c].type, focus = web_focus == c;
    const char* v = web_fval[c];
    if (t == f_submit || t == f_button) {
        const char* label = web_ctls[c].opt0 >= 0 ? web_hrefs + web_ctls[c].opt0 : v;
        web_rbox(x, y, wpx, 24, 5, t == f_submit ? 0x3D6FB4 : 0xECECEC, t == f_submit ? 0x2F5B99 : 0xB4B4B4);
        gfx_text(x + (wpx - gfx_text_w(label)) / 2, y + 4, label, t == f_submit ? 0xFFFFFF : 0x202020, gfx_none);
    } else if (t == f_check) {
        web_rbox(x + 4, y + 4, 16, 16, 4, web_ctls[c].checked ? 0x3D6FB4 : 0xFFFFFF, 0x808080);
        if (web_ctls[c].checked) { gfx_line16((x + 8) * 16, (y + 12) * 16, (x + 11) * 16, (y + 15) * 16, 30, 0xFFFFFF, 256); gfx_line16((x + 11) * 16, (y + 15) * 16, (x + 16) * 16, (y + 8) * 16, 30, 0xFFFFFF, 256); }
    } else if (t == f_radio) {
        web_rbox(x + 4, y + 4, 16, 16, 8, 0xFFFFFF, 0x808080);
        if (web_ctls[c].checked) gfx_rrect16((x + 8) * 16, (y + 8) * 16, 8 * 16, 8 * 16, 4 * 16, 0x3D6FB4, 0x3D6FB4, 256, 16);
    } else {
        web_rbox(x, y, wpx, 24, 4, 0xFFFFFF, focus ? 0x3D6FB4 : 0xA8A8A8);
        gfx_clip_push(x + 5, y, wpx - (t == f_select ? 22 : 10), 24);
        if (t == f_select) {
            if (web_ctls[c].nopt) gfx_text(x + 7, y + 4, web_opt(c, web_ctls[c].sel, 1), 0x202020, gfx_none);
        } else {
            char shown[web_fval_len];
            int n = 0; while (v[n]) { shown[n] = t == f_pass ? '*' : v[n]; n++; }
            shown[n] = 0;
            int over = gfx_text_w(shown) - (wpx - 16), tx = x + 7 - (over > 0 ? over : 0);
            const char* hint = web_ctls[c].opt0 >= 0 && !n && !focus ? web_hrefs + web_ctls[c].opt0 : "";
            gfx_text(tx, y + 4, n ? shown : hint, n ? 0x202020 : 0x909090, gfx_none);
            if (focus && ((pit_ticks / 50) & 1) == 0) gfx_fill(tx + gfx_text_w(shown) + 1, y + 4, 2, 15, 0x202020);
        }
        gfx_clip_pop();
        if (t == f_select) {
            int ax = x + wpx - 12; gfx_line16((ax - 4) * 16, (y + 10) * 16, ax * 16, (y + 14) * 16, 24, 0x505050, 256); gfx_line16(ax * 16, (y + 14) * 16, (ax + 4) * 16, (y + 10) * 16, 24, 0x505050, 256);
            if (web_pop == c) { web_pop_x = x; web_pop_y = y + 25; web_pop_w = wpx; }
        }
    }
}

static void web_draw_line(const struct web_line* l, int ox, int oy) {   // ox, oy: where the page's corner is on the screen
    int pen = (ox + l->x) * 64, r = web_run_at(l->p), y = oy + l->y, end = l->p + l->len;
    int sa = 0, sb = 0;
    if (sel_slot >= 0 && wins[sel_slot].type == win_web) sel_get(&wins[sel_slot], &sa, &sb);
    int li = 0, hi = web_nlinks;                      // the first link that ends after the line starts
    while (li < hi) { int m = (li + hi) / 2; if (web_links[m].b <= l->p) li = m + 1; else hi = m; }
    if (l->mark) {
        int by = y + l->base, fg = web_runs[r].fg;
        if (l->mark < 0) gfx_rrect16((ox + l->x - 15) * 16, (by - 8) * 16, 5 * 16, 5 * 16, 40, (uint32_t)fg, (uint32_t)fg, 256, 16);
        else { char t[16]; int n = 0; t[0] = 0; sb_num(t, &n, (uint32_t)l->mark); sb_str(t, &n, "."); gfx_text_font(font_w16, ox + l->x - 7 - gfx_text_font_w(font_w16, t), by - gfx_font_base(font_w16), t, (uint32_t)fg); }
    }
    for (int p = l->p, k; p < end; p += k) {
        while (r + 1 < web_nruns && web_runs[r + 1].a <= p) r++;
        const struct web_run* q = &web_runs[r];
        int as, ds, w = web_char(p, end, q->font, l->av, &as, &ds, &k), x0 = (pen + 32) >> 6, x1 = (pen + w + 32) >> 6;
        char c = web_text[p];
        while (li < web_nlinks && web_links[li].b <= p) li++;
        if (p >= web_find_at && p < web_find_at + web_find_len) gfx_fill(x0, y, x1 - x0, l->h, 0xFFD34D);   // ctrl+f's match
        else if (p >= sa && p < sb) gfx_fill(x0, y, x1 - x0, l->h, 0xB4D5FE);
        else if (q->bg >= 0) gfx_fill(x0, y + l->base - gfx_font_base(q->font) - 1, x1 - x0, gfx_font_h(q->font) + 2, (uint32_t)q->bg);
        if (c == '\1') {
            int im = web_img_at(p), dw, dh, ok = web_img_size(im, l->av, &dw, &dh);
            int iy = y + l->base - dh;
            if (ok && web_imgs[im].state == 1) gfx_image(x0, iy, dw, dh, web_imgs[im].px, web_imgs[im].w, web_imgs[im].h);
            else if (ok) { gfx_fill(x0, iy, dw, dh, 0xEEEEEE); if (dw > 40 && dh > 18) { gfx_clip_push(x0 + 4, iy, dw - 8, dh); gfx_text(x0 + 6, iy + 4, web_hrefs + web_imgs[im].alt, 0x909090, gfx_none); gfx_clip_pop(); } }
            else if (dw) gfx_text(x0, y + l->base - 13, web_hrefs + web_imgs[im].alt, li < web_nlinks && web_links[li].a <= p ? col_link : 0x707070, gfx_none);
        } else if (c == '\2') {
            int ct = web_ctl_at(p);
            if (ct >= 0) web_draw_ctl(ct, x0, y + l->base - 17, x1 - x0);
        } else if (c != '\3') {
            if (c != ' ') gfx_char(q->font, pen, y + l->base - gfx_font_base(q->font), (uint8_t)c, (uint32_t)q->fg, q->ital);
            if (q->under) gfx_hline(x0, y + l->base + 2, x1 - x0, (uint32_t)q->fg);
        }
        pen += w;
    }
}

static void web_draw_page(struct Win* w, int ox, int oy, int pw, int ph) {
    web_clamp(w);
    gfx_fill(ox, oy, pw, ph, (uint32_t)web_canvas);
    gfx_clip_push(ox, oy, pw, ph);
    int top = web_scroll, bot = web_scroll + ph, py = oy - web_scroll;
    for (int i = 1; i < web_nnd; i++) {               // boxes: in page order, so inner ones cover outer ones
        const struct web_node* d = &web_nd[i];
        if (d->type == n_text || d->y >= bot || d->y + d->h <= top) continue;
        int x = ox + d->x, y = py + d->y;
        if (d->bg >= 0) gfx_fill(x, y, d->bx, d->h, (uint32_t)d->bg);
        if (d->bw[0]) gfx_fill(x, y, d->bx, d->bw[0], (uint32_t)d->bcol);
        if (d->bw[2]) gfx_fill(x, y + d->h - d->bw[2], d->bx, d->bw[2], (uint32_t)d->bcol);
        if (d->bw[3]) gfx_fill(x, y, d->bw[3], d->h, (uint32_t)d->bcol);
        if (d->bw[1]) gfx_fill(x + d->bx - d->bw[1], y, d->bw[1], d->h, (uint32_t)d->bcol);
        if (d->maxh && d->full) {                     // how far it's scrolled
            int s = 0, th = web_part(d->h, d->h, d->full);
            for (int k = 0; k < web_nsc; k++) if (web_sc[k].node == i) s = web_sc[k].y;
            gfx_fill(x + d->bx - 6, y, 6, d->h, 0xE8E8E8);
            gfx_fill(x + d->bx - 6, y + web_part(s, d->h - th, d->full - d->h), 6, th, 0xA0A0A0);
        }
    }
    for (int i = 0; i < web_nln; i++) if (web_ln[i].y < bot && web_ln[i].y + web_ln[i].h > top) web_draw_line(&web_ln[i], ox, py);
    if (web_pop >= web_nctls) web_pop = -1;
    if (web_pop >= 0) {                               // an open dropdown, over everything
        int n = web_ctls[web_pop].nopt, rows = n < web_pop_rows ? n : web_pop_rows;
        if (web_pop_top > n - rows) web_pop_top = n - rows;
        if (web_pop_top < 0) web_pop_top = 0;
        if (web_pop_y + rows * web_pop_rh + 4 > oy + ph) web_pop_y = oy + ph - rows * web_pop_rh - 4;   // no room below
        web_rbox(web_pop_x, web_pop_y, web_pop_w, rows * web_pop_rh + 4, 4, 0xFFFFFF, 0x808080);
        gfx_clip_push(web_pop_x + 2, web_pop_y, web_pop_w - 4, rows * web_pop_rh + 4);
        for (int i = 0; i < rows; i++) {
            int o = web_pop_top + i, y = web_pop_y + 2 + i * web_pop_rh, on = in_rect(mx, my, web_pop_x, y, web_pop_w, web_pop_rh);
            if (on || o == web_ctls[web_pop].sel) gfx_fill(web_pop_x + 2, y, web_pop_w - 4, web_pop_rh, on ? 0x3D6FB4 : 0xDDE6F2);
            gfx_text(web_pop_x + 8, y + 2, web_opt(web_pop, o, 1), on ? 0xFFFFFF : 0x202020, gfx_none);
        }
        gfx_clip_pop();
    }
    gfx_clip_pop();
}
