// pkg.c - the kittix package manager: installs, removes and checks software packaged as .kpkg files.
//
// a .kpkg file (format 1) is a text header, a blank line, then the contents of its files back to back:
//
//   KPKG 1
//   name=hello                     a-z 0-9 - + . _ , up to 31 characters
//   version=1.2                    numbers and dots compare as numbers (1.10 > 1.9)
//   desc=prints a greeting
//   arch=i686                      i686, or any (data only)
//   maintainer=someone
//   depends=libfoo bar             other packages that must be installed first (optional)
//   optdepends=baz                 nice to have, never required (optional)
//   file=/usr/bin/hello 1234 <sha-256 of those 1234 bytes, 64 hex digits>
//   (one file= line per file, in the order their bytes follow)
//
// files may only go under /usr (never /bin, which boot rewrites, or anyone's home). the installed
// packages are text files in /var/lib/pkg/<name>: the header lines above, plus installed=, origin=
// and the same file= lines. kittix storage saves them with everything else.
//
// an install is all or nothing: everything is checked first (format, paths, sizes, checksums,
// architecture, dependencies, conflicts, memory), then the files are written; if memory runs out
// part way, every file goes back to how it was. nothing reaches the disk until the end (kfs_save),
// so a power cut mid-install leaves the last save, from before it.
#include "kernel.h"

void sha256(const void* data, uint32_t len, uint8_t out[32]);
long long js_host_now_ms(void);
unsigned long long udiv64(unsigned long long n, unsigned long long d, unsigned long long* r);   // js.c (no 64-bit division here)

enum { name_max = 31, files_max = 256, path_max = 128, line_max = 256 };

struct pfile { char path[path_max]; uint32_t len; uint8_t sum[32]; const char* data; };
struct pkg {
    char name[32], version[32], arch[16], desc[line_max], maint[96], depends[line_max], optdepends[line_max];
    int nfiles;
    struct pfile files[files_max];
};
static struct pkg P;                                  // the package being installed (big: kept out of the stack)

static void say(const char* a, const char* b, const char* c) { print(a); if (b) print(b); if (c) print(c); print("\n"); }

// ---- small text helpers
static int hexval(char c) { return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : -1; }
static void hex(const uint8_t* s, char* out) { for (int i = 0; i < 32; i++) { out[2 * i] = "0123456789abcdef"[s[i] >> 4]; out[2 * i + 1] = "0123456789abcdef"[s[i] & 15]; } out[64] = 0; }
static int copy_to(char* dst, int max, const char* s, int n) { if (n >= max) return 0; memcpy(dst, s, (uint32_t)n); dst[n] = 0; return 1; }
static void cat(char* d, const char* s) { while (*d) d++; while (*s) *d++ = *s++; *d = 0; }
static int name_ok(const char* s) {
    int n = 0;
    for (; s[n]; n++) {
        char c = s[n];
        if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-' || c == '+' || c == '.' || c == '_')) return 0;
    }
    return n > 0 && n <= name_max && s[0] != '.';
}
// a path a package may own: /usr/..., every part 1-31 safe characters, no . or .., at most 8 deep
static int path_ok(const char* p) {
    if (strncmp(p, "/usr/", 5)) return 0;
    int parts = 0;
    for (const char* s = p + 1; *s; ) {
        int n = 0;
        while (s[n] && s[n] != '/') {
            char c = s[n];
            if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '-' || c == '+' || c == '.' || c == '_')) return 0;
            n++;
        }
        if (n == 0 || n > 31 || (n == 1 && s[0] == '.') || (n == 2 && s[0] == '.' && s[1] == '.')) return 0;
        parts++;
        s += n;
        if (*s == '/') { s++; if (!*s) return 0; }
    }
    return parts >= 3 && parts <= 8;                  // /usr/<dir>/<file> at least
}
// the word list `list` (space separated) contains `w`
static int has_word(const char* list, const char* w) {
    int n = (int)strlen(w);
    for (const char* s = list; *s; ) {
        while (*s == ' ') s++;
        int k = 0; while (s[k] && s[k] != ' ') k++;
        if (k == n && !strncmp(s, w, (size_t)n)) return 1;
        s += k;
    }
    return 0;
}

// ---- reading a header (a .kpkg's or a database entry's): fills P. returns where the data starts
// (just past the blank line) or -1 with *err set
static int parse(const char* t, uint32_t len, int db, const char** err) {
    memset(&P, 0, sizeof P);
    uint32_t i = 0;
    if (!db) {
        if (len < 7 || memcmp(t, "KPKG ", 5)) { *err = "not a kittix package"; return -1; }
        if (memcmp(t, "KPKG 1\n", 7)) { *err = "made for a newer pkg (unknown format version)"; return -1; }
        i = 7;
    }
    while (1) {
        if (i >= len) { if (db) break; *err = "cut short (no end of header)"; return -1; }
        uint32_t e = i;
        while (e < len && t[e] != '\n') e++;
        if (e == len && !db) { *err = "cut short"; return -1; }
        int n = (int)(e - i);
        const char* l = t + i;
        i = e + 1;
        if (n == 0) { if (db) continue; break; }
        int k = 0; while (k < n && l[k] != '=') k++;
        if (k == n) { *err = "a header line has no ="; return -1; }
        const char* v = l + k + 1; int vn = n - k - 1;
        int ok = 1;
        if (k == 4 && !memcmp(l, "name", 4)) ok = copy_to(P.name, sizeof P.name, v, vn);
        else if (k == 7 && !memcmp(l, "version", 7)) ok = copy_to(P.version, sizeof P.version, v, vn);
        else if (k == 4 && !memcmp(l, "desc", 4)) ok = copy_to(P.desc, sizeof P.desc, v, vn);
        else if (k == 4 && !memcmp(l, "arch", 4)) ok = copy_to(P.arch, sizeof P.arch, v, vn);
        else if (k == 10 && !memcmp(l, "maintainer", 10)) ok = copy_to(P.maint, sizeof P.maint, v, vn);
        else if (k == 7 && !memcmp(l, "depends", 7)) ok = copy_to(P.depends, sizeof P.depends, v, vn);
        else if (k == 10 && !memcmp(l, "optdepends", 10)) ok = copy_to(P.optdepends, sizeof P.optdepends, v, vn);
        else if (k == 4 && !memcmp(l, "file", 4)) {     // file=<path> <length> <sha-256>
            if (P.nfiles >= files_max) { *err = "too many files"; return -1; }
            struct pfile* f = &P.files[P.nfiles++];
            int a = 0; while (a < vn && v[a] != ' ') a++;
            if (!copy_to(f->path, path_max, v, a) || a >= vn) { *err = "a bad file= line"; return -1; }
            int b = a + 1; uint32_t num = 0; int digits = 0;
            while (b < vn && v[b] >= '0' && v[b] <= '9') { if (num > 0x0FFFFFFFu) { *err = "a file is too big"; return -1; } num = num * 10 + (uint32_t)(v[b++] - '0'); digits++; }
            if (!digits || b >= vn || v[b] != ' ' || vn - b - 1 != 64) { *err = "a bad file= line"; return -1; }
            f->len = num;
            for (int h = 0; h < 32; h++) {
                int x = hexval(v[b + 1 + 2 * h]), y = hexval(v[b + 2 + 2 * h]);
                if (x < 0 || y < 0) { *err = "a bad checksum"; return -1; }
                f->sum[h] = (uint8_t)(x << 4 | y);
            }
        }
        // other keys (installed=, origin=, ones a later format adds) are skipped
        if (!ok) { *err = "a header value is too long"; return -1; }
    }
    if (!name_ok(P.name)) { *err = "missing or bad name"; return -1; }
    if (!P.version[0]) { *err = "missing version"; return -1; }
    for (const char* c = P.depends; *c; c++) if (*c != ' ' && !((*c >= 'a' && *c <= 'z') || (*c >= '0' && *c <= '9') || *c == '-' || *c == '+' || *c == '.' || *c == '_')) { *err = "bad depends"; return -1; }
    for (int a = 0; a < P.nfiles; a++) {
        if (!path_ok(P.files[a].path)) { *err = "a file path outside /usr or not allowed"; return -1; }
        for (int b = 0; b < a; b++) if (!strcmp(P.files[a].path, P.files[b].path)) { *err = "the same file twice"; return -1; }
    }
    return (int)i;
}

// ---- the database
static struct FSNode* db_dir(void) { return ensure_path("/var/lib/pkg", 0); }
static struct FSNode* db_entry(const char* name) {
    struct FSNode* d = db_dir();
    if (!d || !name_ok(name)) return 0;
    for (struct FSNode* c = d->first_child; c; c = c->next_sibling) if (!c->is_dir && !strcmp(c->name, name)) return c;
    return 0;
}
// loads an installed package's entry into P. 0 = not installed (or a damaged entry)
static int db_load(const char* name) {
    struct FSNode* e = db_entry(name);
    const char* err;
    return e && parse(e->data, (uint32_t)strlen(e->data), 1, &err) >= 0;
}
// the installed package (other than `except`) that owns this path: its name, or 0
static const char* owner_of(const char* path, const char* except) {
    static char who[32];
    struct FSNode* d = db_dir();
    if (!d) return 0;
    char needle[path_max + 8];
    needle[0] = 0; cat(needle, "file="); cat(needle, path); cat(needle, " ");
    int nl = (int)strlen(needle);
    for (struct FSNode* c = d->first_child; c; c = c->next_sibling) {
        if (c->is_dir || (except && !strcmp(c->name, except))) continue;
        for (const char* s = c->data; *s; ) {
            if (!strncmp(s, needle, (size_t)nl)) { strcpy(who, c->name); return who; }
            while (*s && *s != '\n') s++;
            if (*s) s++;
        }
    }
    return 0;
}
// installed packages that list `name` in depends=: printed, and how many
static int dependents(const char* name, int show) {
    struct FSNode* d = db_dir();
    int n = 0;
    for (struct FSNode* c = d ? d->first_child : 0; c; c = c->next_sibling) {
        if (c->is_dir) continue;
        const char* s = c->data;
        while (*s && strncmp(s, "depends=", 8)) { while (*s && *s != '\n') s++; if (*s) s++; }
        if (!*s) continue;
        char line[line_max]; int k = 0; s += 8;
        while (*s && *s != '\n' && k < line_max - 1) line[k++] = *s++;
        line[k] = 0;
        if (has_word(line, name)) { if (show) { print(n ? ", " : ""); print(c->name); } n++; }
    }
    return n;
}

// ---- installing
struct undo { struct FSNode* node; int created; char* data; uint32_t cap, size; };
static struct undo U[files_max];

static void split(const char* path, char* dir, char* leaf) {   // "/usr/bin/x" -> "/usr/bin", "x"
    int n = (int)strlen(path), s = n;
    while (s > 0 && path[s - 1] != '/') s--;
    memcpy(dir, path, (uint32_t)(s - 1)); dir[s - 1] = 0;
    strcpy(leaf, path + s);
}
static void prune_dirs(const char* path) {           // removes folders left empty above a removed file
    char dir[path_max], leaf[32];
    strcpy(dir, path);
    while (1) {
        char up[path_max];
        split(dir, up, leaf);
        int depth = 0;
        for (const char* c = up; *c; c++) depth += *c == '/';
        if (depth < 3) return;                        // never /usr or /usr/<x> (bin, share, ...)
        struct FSNode* d = vfs_lookup(up);
        if (!d || !d->is_dir || d->first_child || d->sys) return;
        vfs_delete(d);
        strcpy(dir, up);
    }
}

// installs the package in `t` (len bytes). origin: where it came from (for pkg info)
static int install_buf(const char* t, uint32_t len, const char* origin) {
    const char* err = 0;
    int at = parse(t, len, 0, &err);
    if (at < 0) { say("pkg: not installed: ", err, ""); return 0; }
    // 1. the data must be exactly what the header lists, and match every checksum
    uint32_t total = 0, pos = (uint32_t)at;
    for (int i = 0; i < P.nfiles; i++) {
        struct pfile* f = &P.files[i];
        if (f->len > len - pos) { say("pkg: not installed: the package is cut short (damaged download?)", 0, 0); return 0; }
        f->data = t + pos;
        uint8_t sum[32];
        sha256(f->data, f->len, sum);
        if (memcmp(sum, f->sum, 32)) { say("pkg: not installed: checksum mismatch for ", f->path, " (damaged package)"); return 0; }
        pos += f->len; total += f->len;
    }
    if (pos != len) { say("pkg: not installed: extra bytes after the files (damaged package)", 0, 0); return 0; }
    // 2. architecture and dependencies
    if (strcmp(P.arch, "i686") && strcmp(P.arch, "any")) { say("pkg: not installed: built for ", P.arch[0] ? P.arch : "an unknown cpu", ", this is i686"); return 0; }
    static struct pkg incoming;
    memcpy(&incoming, &P, sizeof P);
    char missing[line_max]; missing[0] = 0;
    for (const char* s = incoming.depends; *s; ) {
        while (*s == ' ') s++;
        char w[32]; int k = 0;
        while (s[k] && s[k] != ' ') { if (k < 31) w[k] = s[k]; k++; }
        w[k < 31 ? k : 31] = 0; s += k;
        if (w[0] && strcmp(w, incoming.name) && !db_entry(w)) { cat(missing, " "); cat(missing, w); }
    }
    if (missing[0]) { say("pkg: not installed: it needs packages that aren't installed:", missing, ""); return 0; }
    // 3. what is installed now (a reinstall or upgrade keeps its own files)
    int had = db_load(incoming.name);
    static struct pkg old;
    if (had) memcpy(&old, &P, sizeof P); else old.nfiles = 0;
    memcpy(&P, &incoming, sizeof P);
    // 4. conflicts: a file another package owns, a folder in the way, or a file nobody owns
    for (int i = 0; i < P.nfiles; i++) {
        const char* who = owner_of(P.files[i].path, P.name);
        if (who) { say("pkg: not installed: ", P.files[i].path, ""); say("     already belongs to package ", who, ""); return 0; }
        struct FSNode* n = vfs_lookup(P.files[i].path);
        int mine = 0;
        for (int k = 0; k < old.nfiles; k++) if (!strcmp(old.files[k].path, P.files[i].path)) mine = 1;
        if (n && (n->is_dir || !mine)) { say("pkg: not installed: ", P.files[i].path, " is already there and isn't part of this package"); return 0; }
        char dir[path_max], leaf[32];
        split(P.files[i].path, dir, leaf);
        if (!strcmp(dir, "/usr/bin")) {               // /bin is searched first: a built-in would hide it
            char b[path_max]; b[0] = 0; cat(b, "/bin/"); cat(b, leaf);
            if (vfs_lookup(b)) { say("pkg: not installed: ", leaf, " is already a built-in program (/bin)"); return 0; }
        }
        for (char* c = dir + 1; ; c++) {              // a file where a folder must go
            char save = *c;
            if (save == '/' || !save) {
                *c = 0;
                struct FSNode* d = vfs_lookup(dir);
                *c = save;
                if (d && !d->is_dir) { say("pkg: not installed: a file is in the way of folder ", dir, ""); return 0; }
            }
            if (!save) break;
        }
    }
    // 5. memory: the files plus some room for folders and the database entry
    if (total + 64u * 1024 + (uint32_t)P.nfiles * 1024 > heap_size - heap_offset) { say("pkg: not installed: not enough file memory", 0, 0); return 0; }

    // 6. write. every change is noted in U, so a failure can put everything back
    int nu = 0, ok = 1;
    for (int i = 0; i < P.nfiles && ok; i++) {
        struct pfile* f = &P.files[i];
        char dir[path_max], leaf[32];
        split(f->path, dir, leaf);
        struct FSNode* d = ensure_path(dir, 0);
        struct FSNode* n = d ? vfs_lookup(f->path) : 0;
        int created = 0;
        if (d && !n) { n = vfs_mk_child(d, leaf, 0); created = 1; }
        if (!n) { ok = 0; break; }
        U[nu].node = n; U[nu].created = created; U[nu].data = n->data; U[nu].cap = n->cap; U[nu].size = n->size;
        nu++;
        n->cap = 0;                                   // detach the old contents (kept in U until the end)
        if (!vfs_write(n, f->data, f->len)) ok = 0;
        else if (f->len >= 4 && !memcmp(f->data, "\177ELF", 4)) n->size = f->len;   // programs are binary
    }
    // the database entry
    struct FSNode* e = 0;
    char* entry = 0;
    if (ok) {
        uint32_t need = 1024 + (uint32_t)P.nfiles * (path_max + 90);
        entry = (char*)kmalloc(need);
        struct FSNode* d = db_dir();
        e = d ? db_entry(P.name) : 0;
        if (d && !e) e = vfs_mk_child(d, P.name, 0);
        if (!entry || !e) ok = 0;
    }
    if (ok) {
        char num[24];
        entry[0] = 0;
        cat(entry, "name="); cat(entry, P.name); cat(entry, "\nversion="); cat(entry, P.version);
        cat(entry, "\ndesc="); cat(entry, P.desc); cat(entry, "\narch="); cat(entry, P.arch);
        cat(entry, "\nmaintainer="); cat(entry, P.maint); cat(entry, "\ndepends="); cat(entry, P.depends);
        cat(entry, "\noptdepends="); cat(entry, P.optdepends);
        uint32_t now = (uint32_t)udiv64((unsigned long long)js_host_now_ms(), 1000, 0);   // seconds since 1970
        int k = 0; char rev[24];
        uint32_t v = now;
        do { rev[k++] = (char)('0' + v % 10); v /= 10; } while (v);
        for (int j = 0; j < k; j++) num[j] = rev[k - 1 - j];
        num[k] = 0;
        cat(entry, "\ninstalled="); cat(entry, num); cat(entry, "\norigin="); cat(entry, origin);
        for (int i = 0; i < P.nfiles; i++) {
            char h[65], len_s[12]; int m = 0; uint32_t x = P.files[i].len;
            do { rev[m++] = (char)('0' + x % 10); x /= 10; } while (x);
            for (int j = 0; j < m; j++) len_s[j] = rev[m - 1 - j];
            len_s[m] = 0;
            hex(P.files[i].sum, h);
            cat(entry, "\nfile="); cat(entry, P.files[i].path); cat(entry, " "); cat(entry, len_s); cat(entry, " "); cat(entry, h);
        }
        cat(entry, "\n");
        if (!vfs_write(e, entry, (uint32_t)strlen(entry))) ok = 0;
    }
    if (entry) kfree(entry);
    if (!ok) {                                        // put everything back
        for (int i = nu - 1; i >= 0; i--) {
            struct FSNode* n = U[i].node;
            if (U[i].created) { vfs_delete(n); prune_dirs(P.files[i].path); continue; }
            if (n->cap) kfree(n->data);
            n->data = U[i].data; n->cap = U[i].cap; n->size = U[i].size;
        }
        if (e && !had) vfs_delete(e);
        say("pkg: not installed: out of file memory (nothing was changed)", 0, 0);
        return 0;
    }
    for (int i = 0; i < nu; i++) if (U[i].cap) kfree(U[i].data);   // the replaced contents
    // files the old version had and this one doesn't
    for (int k = 0; k < old.nfiles; k++) {
        int still = 0;
        for (int i = 0; i < P.nfiles; i++) if (!strcmp(old.files[k].path, P.files[i].path)) still = 1;
        struct FSNode* n = still ? 0 : vfs_lookup(old.files[k].path);
        if (n && !n->is_dir) { vfs_delete(n); prune_dirs(old.files[k].path); }
    }
    print("pkg: installed "); print(P.name); print(" "); print(P.version);
    if (had) { print(" (was "); print(old.version); print(")"); }
    print("\n");
    if (P.optdepends[0]) say("     optional extras: ", P.optdepends, "");
    if (!kfs_save(0)) say("pkg: warning: saving to kittix storage failed; it is installed until you reboot", 0, 0);
    return 1;
}

// ---- commands
static int need_root(void) {
    if (users[current_user].is_superuser) return 1;
    print("pkg: changing installed software needs a superuser: use sudo pkg ...\n");
    return 0;
}
static void cmd_install(const char* arg) {
    if (!need_root()) return;
    struct FSNode* f = vfs_lookup(arg);
    if (!f || f->is_dir) {
        say("pkg: no such file: ", arg, "");
        print("     (installing from a repository comes with pkg refresh; for now give a .kpkg file)\n");
        return;
    }
    uint32_t len = f->size ? f->size : (uint32_t)strlen(f->data);
    char origin[path_max + 8]; origin[0] = 0;
    cat(origin, "local:");
    int n = (int)strlen(arg); if (n > path_max - 1) n = path_max - 1;
    memcpy(origin + 6, arg, (uint32_t)n); origin[6 + n] = 0;
    install_buf(f->data, len, origin);
}
static void cmd_remove(const char* args) {
    if (!need_root()) return;
    int force = 0;
    if (!strncmp(args, "-f ", 3)) { force = 1; args += 3; while (*args == ' ') args++; }
    if (!db_load(args)) { say("pkg: not installed: ", args, ""); return; }
    if (!force && dependents(P.name, 0)) {
        print("pkg: not removed: needed by "); dependents(P.name, 1);
        print("\n     remove those first, or force it: sudo pkg remove -f "); print(P.name); print("\n");
        return;
    }
    int gone = 0, changed = 0;
    for (int i = 0; i < P.nfiles; i++) {
        struct FSNode* n = vfs_lookup(P.files[i].path);
        if (!n || n->is_dir) continue;
        uint8_t sum[32];                              // keep a file someone changed after installing it
        sha256(n->data, n->size ? n->size : (uint32_t)strlen(n->data), sum);
        if (memcmp(sum, P.files[i].sum, 32)) { say("     kept (you changed it): ", P.files[i].path, ""); changed++; continue; }
        if (vfs_delete(n)) { gone++; prune_dirs(P.files[i].path); }
    }
    struct FSNode* e = db_entry(P.name);
    if (e) vfs_delete(e);
    print("pkg: removed "); print(P.name); print(" ("); print_uint((uint32_t)gone); print(" files)\n");
    (void)changed;
    if (!kfs_save(0)) say("pkg: warning: saving to kittix storage failed", 0, 0);
}
static void cmd_list(void) {
    struct FSNode* d = db_dir();
    int n = 0;
    static char names[512][32];                       // sorted by name
    for (struct FSNode* c = d ? d->first_child : 0; c && n < 512; c = c->next_sibling) if (!c->is_dir) strcpy(names[n++], c->name);
    for (int i = 1; i < n; i++) for (int j = i; j > 0 && strcmp(names[j - 1], names[j]) > 0; j--) { char t[32]; strcpy(t, names[j]); strcpy(names[j], names[j - 1]); strcpy(names[j - 1], t); }
    for (int i = 0; i < n; i++) if (db_load(names[i])) { print(P.name); print(" "); print(P.version); print("  "); print(P.desc); print("\n"); }
    if (!n) print("no packages installed. sudo pkg install <file.kpkg> installs one.\n");
}
static void cmd_info(const char* arg) {
    struct FSNode* f = 0;
    int installed = db_load(arg);
    if (!installed) {                                 // a package file?
        const char* err;
        f = vfs_lookup(arg);
        if (!f || f->is_dir || parse(f->data, f->size ? f->size : (uint32_t)strlen(f->data), 0, &err) < 0) { say("pkg: not installed, and not a package file: ", arg, ""); return; }
    }
    say("name:         ", P.name, "");
    say("version:      ", P.version, "");
    say("description:  ", P.desc, "");
    say("architecture: ", P.arch, "");
    say("maintainer:   ", P.maint, "");
    say("depends on:   ", P.depends[0] ? P.depends : "nothing", "");
    if (P.optdepends[0]) say("optional:     ", P.optdepends, "");
    if (installed) {
        struct FSNode* e = db_entry(P.name);
        for (const char* s = e->data; *s; ) {
            if (!strncmp(s, "origin=", 7) || !strncmp(s, "installed=", 10)) {
                char l[line_max]; int k = 0;
                while (s[k] && s[k] != '\n' && k < line_max - 1) { l[k] = s[k]; k++; }
                l[k] = 0; say("              ", l, "");
            }
            while (*s && *s != '\n') s++;
            if (*s) s++;
        }
        print("needed by:    "); if (!dependents(P.name, 1)) print("nothing"); print("\n");
    } else print("(not installed: this is the file's information)\n");
    print("files:\n");
    for (int i = 0; i < P.nfiles; i++) { print("  "); print(P.files[i].path); print(" ("); print_uint(P.files[i].len); print(" bytes)\n"); }
}
// checks every installed file against its checksum
static void cmd_verify(const char* arg) {
    struct FSNode* d = db_dir();
    int bad = 0, checked = 0;
    for (struct FSNode* c = d ? d->first_child : 0; c; c = c->next_sibling) {
        if (c->is_dir || (arg[0] && strcmp(arg, c->name))) continue;
        if (!db_load(c->name)) { say("pkg: damaged database entry: ", c->name, ""); bad++; continue; }
        for (int i = 0; i < P.nfiles; i++) {
            struct FSNode* n = vfs_lookup(P.files[i].path);
            uint8_t sum[32];
            if (n && !n->is_dir) sha256(n->data, n->size ? n->size : (uint32_t)strlen(n->data), sum);
            if (!n || n->is_dir) { print(P.name); say(": missing ", P.files[i].path, ""); bad++; }
            else if (memcmp(sum, P.files[i].sum, 32)) { print(P.name); say(": changed ", P.files[i].path, ""); bad++; }
            checked++;
        }
        for (const char* s = P.depends; *s; ) {
            while (*s == ' ') s++;
            char w[32]; int k = 0;
            while (s[k] && s[k] != ' ') { if (k < 31) w[k] = s[k]; k++; }
            w[k < 31 ? k : 31] = 0; s += k;
            if (w[0] && !db_entry(w)) { print(c->name); say(": needs ", w, ", which is not installed"); bad++; }
        }
    }
    print("pkg: checked "); print_uint((uint32_t)checked); print(" files, ");
    if (bad) { print_uint((uint32_t)bad); print(" problems\n"); } else print("all fine\n");
}
// packages a program you built: pkg make <name> <version> <program> [description]
static void cmd_make(const char* args) {
    char name[64], ver[32], src[path_max]; const char* desc;
    int k = 0;
    while (*args == ' ') args++;
    while (*args && *args != ' ' && k < 63) name[k++] = *args++; name[k] = 0;
    while (*args == ' ') args++;
    k = 0; while (*args && *args != ' ' && k < 31) ver[k++] = *args++; ver[k] = 0;
    while (*args == ' ') args++;
    k = 0; while (*args && *args != ' ' && k < path_max - 1) src[k++] = *args++; src[k] = 0;
    while (*args == ' ') args++;
    desc = args;
    if (!name_ok(name) || !ver[0] || !src[0]) { print("usage: pkg make <name> <version> <program file> [description]\n"); return; }
    struct FSNode* f = vfs_lookup(src);
    if (!f || f->is_dir) { say("pkg: no such file: ", src, ""); return; }
    uint32_t len = f->size ? f->size : (uint32_t)strlen(f->data);
    int prog = len >= 4 && !memcmp(f->data, "\177ELF", 4);
    uint8_t sum[32]; char h[65], ls[12], rev[12]; int m = 0; uint32_t x = len;
    sha256(f->data, len, sum); hex(sum, h);
    do { rev[m++] = (char)('0' + x % 10); x /= 10; } while (x);
    for (int j = 0; j < m; j++) ls[j] = rev[m - 1 - j];
    ls[m] = 0;
    char head[1024]; head[0] = 0;
    cat(head, "KPKG 1\nname="); cat(head, name); cat(head, "\nversion="); cat(head, ver);
    cat(head, "\ndesc="); { int dl = (int)strlen(desc); if (dl > 200) dl = 200; char d2[201]; memcpy(d2, desc, (uint32_t)dl); d2[dl] = 0; for (int i = 0; i < dl; i++) if (d2[i] == '\n') d2[i] = ' '; cat(head, d2); }
    cat(head, prog ? "\narch=i686" : "\narch=any"); cat(head, "\nmaintainer="); cat(head, users[current_user].name);
    cat(head, prog ? "\nfile=/usr/bin/" : "\nfile=/usr/share/"); cat(head, name);
    cat(head, " "); cat(head, ls); cat(head, " "); cat(head, h); cat(head, "\n\n");
    char out[96]; out[0] = 0; cat(out, name); cat(out, "-"); cat(out, ver); cat(out, ".kpkg");
    vfs_touch(out);
    struct FSNode* o = vfs_lookup(out);
    uint32_t hl = (uint32_t)strlen(head);
    char* buf = (char*)kmalloc(hl + len + 1);
    if (!o || !buf) { kfree(buf); say("pkg: can't write ", out, " (permission or memory)"); return; }
    memcpy(buf, head, hl); memcpy(buf + hl, f->data, len);
    int ok = vfs_write(o, buf, hl + len);
    kfree(buf);
    if (!ok) { say("pkg: out of file memory", 0, 0); return; }
    o->size = hl + len;                               // binary: its length counts, not the first zero byte
    say("pkg: made ", out, prog ? " (installs to /usr/bin)" : " (installs to /usr/share)");
}

void cmd_pkg(const char* args) {
    while (*args == ' ') args++;
    char sub[16]; int k = 0;
    while (args[k] && args[k] != ' ' && k < 15) { sub[k] = args[k]; k++; }
    sub[k] = 0;
    const char* rest = args + k;
    while (*rest == ' ') rest++;
    if (!strcmp(sub, "install") && rest[0]) cmd_install(rest);
    else if (!strcmp(sub, "remove") && rest[0]) cmd_remove(rest);
    else if (!strcmp(sub, "list")) cmd_list();
    else if (!strcmp(sub, "info") && rest[0]) cmd_info(rest);
    else if (!strcmp(sub, "verify")) cmd_verify(rest);
    else if (!strcmp(sub, "make")) cmd_make(rest);
    else if (!strcmp(sub, "refresh") || !strcmp(sub, "update") || !strcmp(sub, "upgrade") || !strcmp(sub, "search") || !strcmp(sub, "clean"))
        print("pkg: the online repository isn't built yet (it is the next step)\n");
    else print("usage: pkg install <file.kpkg> | remove [-f] <name> | list | info <name or file> | verify [name]\n"
               "       pkg make <name> <version> <program> [description]   (packages a program you built)\n");
}
