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
#include <bearssl.h>

void sha256(const void* data, uint32_t len, uint8_t out[32]);

enum { name_max = 31, files_max = 256, path_max = 128, line_max = 256 };

struct pfile { char path[path_max]; uint32_t len; uint8_t sum[32]; const char* data; };
struct pkg {
    char name[32], version[32], arch[16], desc[line_max], maint[96], depends[line_max], optdepends[line_max];
    int nfiles;
    struct pfile files[files_max];
};
static struct pkg P;                                  // the package being installed (big: kept out of the stack)
static int as_dep;                                    // the next install is only there because something needs it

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
// compares versions part by part, numbers as numbers: <0, 0, >0
static int vercmp(const char* a, const char* b) {
    while (*a || *b) {
        uint32_t x = 0, y = 0;
        while (*a >= '0' && *a <= '9') x = x * 10 + (uint32_t)(*a++ - '0');
        while (*b >= '0' && *b <= '9') y = y * 10 + (uint32_t)(*b++ - '0');
        if (x != y) return x < y ? -1 : 1;
        if (*a != *b) return (unsigned char)*a < (unsigned char)*b ? -1 : 1;
        if (*a) a++;
        if (*b) b++;
    }
    return 0;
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
        if (!strcmp(dir, "/usr/bin")) {               // built-in commands and /bin come first: they would hide it, or it them
            char b[path_max]; b[0] = 0; cat(b, "/bin/"); cat(b, leaf);
            if (vfs_lookup(b) || is_command(leaf)) { say("pkg: not installed: ", leaf, " is already a built-in command or program"); return 0; }
        }
        for (int k = 0; k < P.nfiles; k++) {         // one of its own files where a folder of another must go
            int n = (int)strlen(P.files[i].path);
            if (!strncmp(P.files[k].path, P.files[i].path, (uint32_t)n) && P.files[k].path[n] == '/') { say("pkg: not installed: the package uses ", P.files[i].path, " as both a file and a folder"); return 0; }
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
    if (total + 4096u + (uint32_t)P.nfiles * 64 > kfs_room()) { say("pkg: not installed: it won't fit in kittix storage (pkg clean, or remove something)", 0, 0); return 0; }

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
        uint32_t now = (uint32_t)udiv64((unsigned long long)now_ms(), 1000, 0);   // seconds since 1970
        int k = 0; char rev[24];
        uint32_t v = now;
        do { rev[k++] = (char)('0' + v % 10); v /= 10; } while (v);
        for (int j = 0; j < k; j++) num[j] = rev[k - 1 - j];
        num[k] = 0;
        cat(entry, "\ninstalled="); cat(entry, num); cat(entry, "\norigin="); cat(entry, origin);
        if (as_dep) cat(entry, "\nreason=dependency");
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
struct rent { char name[32], version[32], arch[16], desc[line_max], depends[line_max], file[96]; uint32_t size; uint8_t sum[32]; };
static int index_load(int quiet);
static struct rent* index_find(const char* name);
static void install_from_repo(const char* name);
static int need_root(void) {
    if (users[current_user].is_superuser) return 1;
    print("pkg: changing installed software needs a superuser: use sudo pkg ...\n");
    return 0;
}
static void cmd_install(const char* arg) {
    if (!need_root()) return;
    struct FSNode* f = vfs_lookup(arg);
    if (!f || f->is_dir) {                            // not a file: a package from the repository
        if (name_ok(arg)) install_from_repo(arg); else say("pkg: no such file or package: ", arg, "");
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
    char deps[line_max]; strcpy(deps, P.depends);     // what was only there for it
    for (const char* s = deps; *s; ) {
        while (*s == ' ') s++;
        char w[32]; int k = 0;
        while (s[k] && s[k] != ' ') { if (k < 31) w[k] = s[k]; k++; }
        w[k < 31 ? k : 31] = 0; s += k;
        struct FSNode* de = w[0] ? db_entry(w) : 0;
        int dep_only = 0;
        for (const char* l = de ? de->data : ""; *l; ) { if (!strncmp(l, "reason=dependency", 17)) dep_only = 1; while (*l && *l != '\n') l++; if (*l) l++; }
        if (dep_only && !dependents(w, 0)) say("pkg: no longer needed: ", w, " (sudo pkg remove it too)");
    }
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
    if (!n) print("no packages installed. pkg search shows what you can install (after pkg refresh).\n");
}
static void cmd_info(const char* arg) {
    struct FSNode* f = 0;
    int installed = db_load(arg);
    if (!installed) {                                 // a package file?
        const char* err;
        f = vfs_lookup(arg);
        if (!f || f->is_dir || parse(f->data, f->size ? f->size : (uint32_t)strlen(f->data), 0, &err) < 0) {
            struct rent* e = index_load(1) ? index_find(arg) : 0;
            if (!e) { say("pkg: not installed, not in the repository, and not a package file: ", arg, ""); return; }
            say("name:         ", e->name, ""); say("version:      ", e->version, ""); say("description:  ", e->desc, "");
            say("architecture: ", e->arch, ""); say("depends on:   ", e->depends[0] ? e->depends : "nothing", "");
            print("size:         "); print_uint(e->size / 1024 + 1); print(" kb\n(not installed: sudo pkg install "); print(e->name); print(")\n");
            return;
        }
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

// ---- the online repository
// /etc/pkg.conf names it (repo=<address>). its repo.db lists every package with its size and sha-256,
// and ends with a sig= line: an ecdsa p-256 signature of everything before it by the kittix repository
// key, whose public half is below. so: the signature proves the index is the official one (authenticity), and the
// index's checksum proves each downloaded package is exactly the one it lists (integrity). an index
// that fails the signature is never used, and a package that fails its checksum is never installed.
// the public half of the repository key (uncompressed p-256 point). the private half signs repo.db
// on the maintainer's pc (build.py --repo) and is never in the source.
static const unsigned char repo_key[65] = { 0x04,0xcf,0x9d,0x5e,0xe0,0x87,0x3c,0x14,0x24,0xc9,0x30,0x3f,0x7a,0x9a,0xe7,0x7c,0x99,0x2f,0x5c,0xb2,0xf3,0x21,0x66,0x86,0x06,0xf7,0x24,0x00,0x7c,0x40,0x04,0x2f,0xaf,0x01,0xfd,0x76,0x60,0x3a,0xc3,0xff,0x38,0xc2,0x64,0x5a,0x7e,0xa0,0x63,0xd4,0x80,0x0a,0x24,0xf5,0xb0,0x03,0xd4,0x00,0x07,0xc1,0x43,0x08,0x18,0x2d,0x51,0xc6,0x53 };
// "04cf9d5ee0873c1424c9303f7a9ae77c992f5cb2f321668606f724007c40042faf01fd76603ac3ff38c2645a7ea063d4800a24f5b003d40007c14308182d51c653"

enum { rents_max = 512 };
static struct rent R[rents_max];
static int nR = -1;                                   // -1: not loaded

static void repo_url(char* out) {                     // from /etc/pkg.conf (made with the official one if missing)
    static const char def[] = "repo=https://raw.githubusercontent.com/meowinknight/kittix/main/repository\n";
    struct FSNode* c = vfs_lookup("/etc/pkg.conf");
    if (!c) { struct FSNode* e = ensure_path("/etc", 0); c = e ? vfs_mk_child(e, "pkg.conf", 0) : 0; if (c) vfs_write(c, def, sizeof def - 1); }
    const char* t = c ? c->data : def;
    out[0] = 0;
    for (const char* l = t; *l; ) {
        if (!strncmp(l, "repo=", 5)) { int k = 0; l += 5; while (l[k] && l[k] != '\n' && l[k] != '\r' && k < 200) { out[k] = l[k]; k++; } while (k && out[k - 1] == '/') k--; out[k] = 0; return; }
        while (*l && *l != '\n') l++;
        if (*l) l++;
    }
}
// downloads url. 0 = failed (said why); else the bytes (kfree them), *len set. expect: the size the
// index promises (0: unknown, up to 4 mb)
static char* fetch(const char* url, uint32_t expect, int* len) {
    char u[net_url_max];
    int n = (int)strlen(url);
    if (n > 255) { say("pkg: address too long", 0, 0); return 0; }
    memcpy(u, url, (uint32_t)n + 1);
    int https = !strncmp(u, "https://", 8);
    uint32_t max = (expect ? expect : (4u << 20)) * 2 + 65536;   // https needs twice the room (see http_get)
    if (max > heap_size - heap_offset) { say("pkg: not enough file memory to download ", url, ""); return 0; }
    char* buf = (char*)kmalloc(max + 1);
    if (!buf) { say("pkg: not enough file memory to download ", url, ""); return 0; }
    const char* err = "";
    *len = http_get(u, buf, (int)max, &err);
    if (*len >= 0 && https && strncmp(u, "https://", 8)) err = "the server redirected to plain http (refused)";
    if (*len < 0 || err[0]) {
        print("pkg: download failed: "); print(url); print("\n     "); print(err[0] ? err : "no answer"); print("\n");
        kfree(buf); return 0;
    }
    return buf;
}
static int unhex(const char* h, uint8_t* out, int n) {
    for (int i = 0; i < n; i++) { int x = hexval(h[2 * i]), y = hexval(h[2 * i + 1]); if (x < 0 || y < 0) return 0; out[i] = (uint8_t)(x << 4 | y); }
    return 1;
}
// checks repo.db's closing sig= line against everything before it. *body: the length of that part
static int sig_ok(const char* db, uint32_t len, uint32_t* body) {
    uint8_t sig[64], h[32];
    int at = (int)len - 1;
    while (at > 0 && db[at - 1] == '\n') at--;    // past the final newline(s)
    while (at > 0 && db[at - 1] != '\n') at--;    // the start of the last line
    if (at <= 0 || len - (uint32_t)at < 4 + 128 || memcmp(db + at, "sig=", 4) || !unhex(db + at + 4, sig, 64)) return 0;
    len = (uint32_t)at - 1;                           // the signed part ends before the blank line's \n
    *body = len;
    sha256(db, len, h);
    br_ec_public_key pk = { BR_EC_secp256r1, (unsigned char*)repo_key, sizeof repo_key };
    return br_ecdsa_i31_vrfy_raw(&br_ec_p256_m31, h, 32, &pk, sig, 64) == 1;
}
// reads an index into R. 0 = malformed
static int index_parse(const char* t, uint32_t len) {
    if (len < 8 || memcmp(t, "KREPO 1\n", 8)) return 0;
    nR = 0;
    struct rent* e = 0;
    for (uint32_t i = 8; i < len; ) {
        uint32_t j = i;
        while (j < len && t[j] != '\n') j++;
        const char* l = t + i; int n = (int)(j - i);
        i = j + 1;
        if (!n) { e = 0; continue; }
        int k = 0; while (k < n && l[k] != '=') k++;
        if (k == n) { nR = -1; return 0; }
        const char* v = l + k + 1; int vn = n - k - 1;
        if (k == 4 && !memcmp(l, "name", 4)) {
            if (nR >= rents_max) break;
            e = &R[nR++]; memset(e, 0, sizeof *e);
            if (!copy_to(e->name, sizeof e->name, v, vn) || !name_ok(e->name)) { nR = -1; return 0; }
            continue;
        }
        if (!e) continue;                             // generated= and other index-wide lines
        int ok = 1;
        if (k == 7 && !memcmp(l, "version", 7)) ok = copy_to(e->version, sizeof e->version, v, vn);
        else if (k == 4 && !memcmp(l, "desc", 4)) ok = copy_to(e->desc, sizeof e->desc, v, vn);
        else if (k == 4 && !memcmp(l, "arch", 4)) ok = copy_to(e->arch, sizeof e->arch, v, vn);
        else if (k == 7 && !memcmp(l, "depends", 7)) ok = copy_to(e->depends, sizeof e->depends, v, vn);
        else if (k == 4 && !memcmp(l, "file", 4)) ok = copy_to(e->file, sizeof e->file, v, vn);
        else if (k == 4 && !memcmp(l, "size", 4)) { uint32_t x = 0; for (int a = 0; a < vn; a++) { if (v[a] < '0' || v[a] > '9' || x > 0x0FFFFFFFu) ok = 0; x = x * 10 + (uint32_t)(v[a] - '0'); } e->size = x; }
        else if (k == 6 && !memcmp(l, "sha256", 6)) ok = vn == 64 && unhex(v, e->sum, 32);
        if (!ok) { nR = -1; return 0; }
    }
    for (int a = 0; a < nR; a++) {                    // a file name can't climb out of the repository
        const char* f = R[a].file;
        if (!f[0] || !R[a].version[0] || !R[a].size || f[0] == '/') { nR = -1; return 0; }
        for (int b = 0; f[b]; b++) if ((f[b] == '.' && f[b + 1] == '.') || f[b] == ':' || f[b] == '?' || f[b] == '#' || f[b] == ' ') { nR = -1; return 0; }
    }
    return 1;
}
static struct FSNode* cache_dir(void) { return ensure_path("/var/cache/pkg", 0); }
static struct FSNode* cache_file(const char* name, int make) {
    struct FSNode* d = cache_dir();
    if (!d) return 0;
    for (struct FSNode* c = d->first_child; c; c = c->next_sibling) if (!strcmp(c->name, name)) return c->is_dir ? 0 : c;
    return make ? vfs_mk_child(d, name, 0) : 0;
}
// the saved index, checked again (a file on disk is only as trustworthy as its signature). quiet: no advice
static int index_load(int quiet) {
    struct FSNode* db = cache_file("repo.db", 0);
    if (!db) { if (!quiet) print("pkg: no package list yet: run pkg refresh first\n"); return 0; }
    uint32_t len = db->size ? db->size : (uint32_t)strlen(db->data), body;
    if (!sig_ok(db->data, len, &body) || !index_parse(db->data, body)) { print("pkg: the saved package list fails its signature check: run pkg refresh\n"); nR = -1; return 0; }
    return 1;
}
static struct rent* index_find(const char* name) { for (int i = 0; i < nR; i++) if (!strcmp(R[i].name, name)) return &R[i]; return 0; }

static int sys_refresh(void);
static void cmd_refresh(void) {
    if (!need_root()) return;
    char base[256], url[300];
    repo_url(base);
    if (strncmp(base, "https://", 8)) { print("pkg: /etc/pkg.conf: the repository must be an https:// address\n"); return; }
    print("pkg: getting the package list from "); print(base); print("\n");
    url[0] = 0; cat(url, base); cat(url, "/repo.db");
    int dl;
    uint32_t body;
    char* db = fetch(url, 0, &dl);
    if (!db) return;
    int ok = sig_ok(db, (uint32_t)dl, &body);
    if (!ok) print("pkg: the package list's SIGNATURE IS WRONG: it is not from the kittix repository or was\n     changed on the way. ignored; the list you had is kept.\n");
    else if (!index_parse(db, body)) { print("pkg: the package list is signed but malformed; ignored\n"); ok = 0; }
    if (ok) {
        struct FSNode* f = cache_file("repo.db", 1);
        if (!f || !vfs_write(f, db, (uint32_t)dl)) { print("pkg: out of file memory\n"); ok = 0; }
        else { print("pkg: "); print_uint((uint32_t)nR); print(" packages available (signature checked)\n"); }
    }
    kfree(db);
    nR = -1;
    if (ok) { sys_refresh(); index_load(1); kfs_save(0); }   // sys_refresh uses R
}

// what installing `name` takes, dependencies first, into order[]. skips what is installed (unless it
// is `name` itself and top is set). 0 = can't (said why)
static char order[64][32];
static int norder;
static int plan(const char* name, int top, char stack[][32], int depth) {
    for (int i = 0; i < depth; i++) if (!strcmp(stack[i], name)) {
        print("pkg: circular dependencies:"); for (int j = i; j < depth; j++) { print(" "); print(stack[j]); print(" ->"); } print(" "); print(name); print("\n");
        return 0;
    }
    for (int i = 0; i < norder; i++) if (!strcmp(order[i], name)) return 1;
    if (!top && db_entry(name)) return 1;
    struct rent* e = index_find(name);
    if (!e) { say("pkg: no package called ", name, " in the repository (pkg search to look)"); return 0; }
    if (depth >= 16 || norder >= 64) { print("pkg: dependencies too deep\n"); return 0; }
    strcpy(stack[depth], name);
    char deps[line_max]; strcpy(deps, e->depends);
    for (const char* s = deps; *s; ) {
        while (*s == ' ') s++;
        char w[32]; int k = 0;
        while (s[k] && s[k] != ' ') { if (k < 31) w[k] = s[k]; k++; }
        w[k < 31 ? k : 31] = 0; s += k;
        if (w[0] && !plan(w, 0, stack, depth + 1)) return 0;
    }
    strcpy(order[norder++], name);
    return 1;
}
// downloads, checks and installs order[] (top: the package asked for, not just needed)
static int run_order(const char* top) {
    char base[256];
    repo_url(base);
    for (int i = 0; i < norder; i++) {
        struct rent* e = index_find(order[i]);
        char url[400]; url[0] = 0; cat(url, base); cat(url, "/"); cat(url, e->file);
        if (e->size * 2 + 8192 > kfs_room()) {      // the download is kept in the cache too, then installed
            say("pkg: ", e->name, ": not enough room in kittix storage for it (sudo pkg clean, or remove something)");
            return 0;
        }
        print("pkg: downloading "); print(e->name); print(" "); print(e->version); print(" ("); print_uint(e->size / 1024 + 1); print(" kb)\n");
        int len;
        char* buf = fetch(url, e->size, &len);
        if (!buf) return 0;
        uint8_t sum[32];
        sha256(buf, (uint32_t)len, sum);
        if ((uint32_t)len != e->size || memcmp(sum, e->sum, 32)) {
            say("pkg: ", e->name, ": the download doesn't match the signed package list (incomplete or tampered); not installed");
            kfree(buf); return 0;
        }
        const char* leaf = e->file;                   // keep it in the cache: /var/cache/pkg/<file name>
        for (const char* c = e->file; *c; c++) if (*c == '/') leaf = c + 1;
        char cname[32]; int cn = 0; while (leaf[cn] && cn < 31) { cname[cn] = leaf[cn]; cn++; } cname[cn] = 0;
        struct FSNode* cf = cache_file(cname, 1);
        if (cf && vfs_write(cf, buf, (uint32_t)len)) cf->size = (uint32_t)len;
        char origin[300]; origin[0] = 0; cat(origin, "repo:"); cat(origin, base);
        as_dep = strcmp(e->name, top) != 0;
        if (db_entry(e->name)) {                      // an upgrade keeps why it was installed
            struct FSNode* old = db_entry(e->name);
            for (const char* l = old->data; *l; ) { if (!strncmp(l, "reason=dependency", 17)) as_dep = 1; while (*l && *l != '\n') l++; if (*l) l++; }
        }
        // the downloaded name must be what the index said it is
        int ok = 0;
        const char* perr;
        if (parse(buf, (uint32_t)len, 0, &perr) < 0) { print("pkg: "); print(e->name); print(": not installed: "); print(perr); print("\n"); }
        else if (strcmp(P.name, e->name) || strcmp(P.version, e->version)) say("pkg: ", e->name, ": the package inside isn't the one the list names; not installed");
        else ok = install_buf(buf, (uint32_t)len, origin);
        as_dep = 0;
        kfree(buf);
        if (!ok) return 0;
    }
    return 1;
}
static void install_from_repo(const char* name) {
    if (!index_load(0)) return;
    char stack[16][32];
    norder = 0;
    if (!plan(name, 1, stack, 0)) return;
    if (norder > 1) { print("pkg: also installing what it needs:"); for (int i = 0; i < norder - 1; i++) { print(" "); print(order[i]); } print("\n"); }
    run_order(name);
}
// what has a newer version in the repository: printed; how many
static int upgradable(int show) {
    struct FSNode* d = db_dir();
    int n = 0;
    for (struct FSNode* c = d ? d->first_child : 0; c; c = c->next_sibling) {
        if (c->is_dir || !db_load(c->name)) continue;
        struct rent* e = index_find(P.name);
        if (!e || vercmp(e->version, P.version) <= 0) continue;
        if (show) { print("  "); print(P.name); print(" "); print(P.version); print(" -> "); print(e->version); print("\n"); }
        n++;
    }
    return n;
}
static void cmd_upgrade(void) {
    if (!need_root() || !index_load(0)) return;
    if (!upgradable(1)) { print("pkg: every package is up to date\n"); return; }
    struct FSNode* d = db_dir();
    static char names[128][32];
    int nn = 0;
    for (struct FSNode* c = d->first_child; c && nn < 128; c = c->next_sibling) {
        if (c->is_dir || !db_load(c->name)) continue;
        struct rent* e = index_find(P.name);
        if (e && vercmp(e->version, P.version) > 0) strcpy(names[nn++], P.name);
    }
    int done = 0;
    for (int i = 0; i < nn; i++) {                    // each one is all or nothing: a failure leaves it as it was
        char stack[16][32];
        norder = 0;
        if (plan(names[i], 1, stack, 0) && run_order(names[i])) done++;
    }
    print("pkg: upgraded "); print_uint((uint32_t)done); print(" of "); print_uint((uint32_t)nn); print("\n");
}
// kittix itself: <repo>/system.db, signed like repo.db, holds one entry, name=kittix, for the kernel.
// apply: if it is newer than the one running, it replaces \EFI\limine\kittix.bin on the efi partition
// (where install-windows.ps1 put it) for the next boot. uses R, so the package list is reloaded after.
// shortcut: only an install made by install-windows.ps1 updates (not a usb stick or installtod disk),
// and only the first one found; handle those if kittix gets other install routes.
// the list is kept in /var/cache/pkg/system.db, so the desktop can tell about it without the network.
static struct rent S;
static int haveS = -1;                                // -1: not loaded, 0: none
static char sys_done[32];                             // the version put in place since boot, waiting for a restart
static int sys_parse(const char* db, uint32_t len) {
    uint32_t body;
    int ok = sig_ok(db, len, &body) && index_parse(db, body) && nR == 1 && !strcmp(R[0].name, "kittix");
    if (ok) { S = R[0]; haveS = 1; }
    nR = -1;
    return ok;
}
static int sys_refresh(void) {
    char url[300];
    repo_url(url);
    if (strncmp(url, "https://", 8)) { print("pkg: /etc/pkg.conf: the repository must be an https:// address\n"); return 0; }
    cat(url, "/system.db");
    int dl;
    char* db = fetch(url, 0, &dl);
    if (!db) return 0;
    int ok = sys_parse(db, (uint32_t)dl);
    if (!ok) print("pkg: the kittix update list fails its signature check; ignored\n");
    else { struct FSNode* f = cache_file("system.db", 1); if (!f || !vfs_write(f, db, (uint32_t)dl)) print("pkg: out of file memory\n"); }
    kfree(db);
    return ok;
}
// for the packages window: 0 = this kittix is the newest known, 1 = *version is out, 2 = it waits for a restart
int sys_newer(const char** version) {
    if (haveS < 0) {
        struct FSNode* f = cache_file("system.db", 0);
        haveS = 0;
        if (f) sys_parse(f->data, f->size ? f->size : (uint32_t)strlen(f->data));
    }
    if (haveS <= 0 || vercmp(S.version, KITTIX_VERSION) <= 0) return 0;
    *version = S.version;
    return strcmp(S.version, sys_done) ? 1 : 2;
}
static void sys_update(int apply) {
    if (apply && !sys_refresh()) return;              // an old list may name a file that is gone
    const char* v;
    int st = sys_newer(&v);
    if (!haveS) return;                               // refresh already said why
    if (!st) { print("pkg: kittix " KITTIX_VERSION " is the newest version\n"); return; }
    if (st == 2) { print("pkg: kittix "); print(v); print(" is already installed: restart to use it\n"); return; }
    print("pkg: kittix "); print(v); print(" is out (this is " KITTIX_VERSION ")\n");
    if (!apply) return;
    char base[256], url[400];
    int dl;
    repo_url(base);
    static const char path[] = "efi/limine/kittix.bin";
    struct Pic f;
    int part = 0;
    while (part < part_count && !fat_find(part, path, &f)) part++;
    if (part == part_count) { print("pkg: kittix isn't installed on this pc's efi partition (running from a usb stick or cd?):\n     get the new kittix.iso from github instead\n"); return; }
    url[0] = 0; cat(url, base); cat(url, "/"); cat(url, S.file);
    char* k = fetch(url, S.size, &dl);
    if (!k) return;
    uint8_t h[32];
    sha256(k, (uint32_t)dl, h);
    int mb = 0;                                       // a multiboot kernel: the magic in its first 8 kb
    for (int i = 0; i + 4 <= dl && i < 8192 && !mb; i += 4) mb = *(uint32_t*)(k + i) == 0x1BADB002;
    const char* err = "";
    if ((uint32_t)dl != S.size || memcmp(h, S.sum, 32)) print("pkg: the downloaded kittix doesn't match its checksum; nothing changed\n");
    else if (!mb) print("pkg: the downloaded file isn't a kittix kernel; nothing changed\n");
    else if (!fat_replace(part, path, (const uint8_t*)k, (uint32_t)dl, &err)) { print("pkg: kittix update failed: "); print(err); print("\n     the old kittix is kept\n"); }
    else { print("pkg: kittix "); print(S.version); print(" installed: restart to use it\n"); strcpy(sys_done, S.version); }
    kfree(k);
}
static void cmd_search(const char* q) {
    if (!index_load(0)) return;
    int found = 0;
    for (int i = 0; i < nR; i++) {
        int hit = !q[0];
        for (int a = 0; !hit && R[i].name[a]; a++) if (!strncmp(R[i].name + a, q, strlen(q))) hit = 1;
        for (int a = 0; !hit && R[i].desc[a]; a++) if (!strncmp(R[i].desc + a, q, strlen(q))) hit = 1;
        if (!hit) continue;
        print(R[i].name); print(" "); print(R[i].version);
        if (db_load(R[i].name)) { print(vercmp(R[i].version, P.version) > 0 ? " [installed: " : " [installed"); if (vercmp(R[i].version, P.version) > 0) { print(P.version); print(", update available"); } print("]"); }
        print("\n    "); print(R[i].desc); print("\n");
        found++;
    }
    if (!found) say("pkg: nothing matches ", q, "");
}
static void cmd_clean(void) {
    if (!need_root()) return;
    struct FSNode* d = cache_dir();
    int n = 0;
    for (struct FSNode* c = d ? d->first_child : 0; c; ) {
        struct FSNode* next = c->next_sibling;
        if (!c->is_dir && strcmp(c->name, "repo.db") && strcmp(c->name, "system.db") && vfs_delete(c)) n++;
        c = next;
    }
    print("pkg: removed "); print_uint((uint32_t)n); print(" downloaded packages from /var/cache/pkg\n");
    kfs_save(0);
}

// ---- for the desktop's packages window (SYS_WM_PKGS)
// every package installed or in the repository, by name: what is installed and what is available
int pkg_rows(struct pkg_row* r, int max) {
    int n = 0;
    if (nR < 0) index_load(1);
    for (int i = 0; nR > 0 && i < nR && n < max; i++) {
        memset(&r[n], 0, sizeof r[n]);
        strcpy(r[n].name, R[i].name); strcpy(r[n].avail, R[i].version);
        int dl = (int)strlen(R[i].desc); if (dl > 95) dl = 95;
        memcpy(r[n].desc, R[i].desc, (uint32_t)dl);
        n++;
    }
    struct FSNode* d = db_dir();
    for (struct FSNode* c = d ? d->first_child : 0; c && n < max; c = c->next_sibling) {
        if (c->is_dir || !db_load(c->name)) continue;
        int k = 0;
        while (k < n && strcmp(r[k].name, P.name)) k++;
        if (k == n) {
            memset(&r[n], 0, sizeof r[n]); strcpy(r[n].name, P.name);
            int dl = (int)strlen(P.desc); if (dl > 95) dl = 95;
            memcpy(r[n].desc, P.desc, (uint32_t)dl);
            n++;
        }
        strcpy(r[k].inst, P.version);
    }
    for (int i = 0; i < n; i++) r[i].newer = r[i].avail[0] && r[i].inst[0] && vercmp(r[i].avail, r[i].inst) > 0;
    for (int i = 1; i < n; i++) for (int j = i; j > 0 && strcmp(r[j - 1].name, r[j].name) > 0; j--) { struct pkg_row t = r[j]; r[j] = r[j - 1]; r[j - 1] = t; }
    return n;
}
// the package the bootloader loaded next to the kernel (iso, build.bat): the desktop. installed like any other, when
// it is newer than what is here. /var/lib/pkg/boot/<name> remembers the version, so one you removed stays removed
void pkg_boot(const char* t, uint32_t len) {
    const char* err;
    if (parse(t, len, 0, &err) < 0) return;
    char name[32], ver[32], path[80] = "/var/lib/pkg/boot/";
    strcpy(name, P.name); strcpy(ver, P.version); cat(path, name);
    struct FSNode* m = vfs_lookup(path);
    if (m && vercmp(ver, m->data) <= 0) return;
    if (db_load(name) && vercmp(ver, P.version) <= 0) return;
    if (!install_buf(t, len, "boot: next to the kernel")) return;
    struct FSNode* d = ensure_path("/var/lib/pkg/boot", 0);
    if (!m && d) m = vfs_mk_child(d, name, 0);
    if (m) vfs_write(m, ver, (uint32_t)strlen(ver));
    kfs_save(0);
}

void cmd_update(const char* args) {
    (void)args;
    if (!users[current_user].is_superuser) { print("update: needs a superuser: sudo update\n"); return; }
    cmd_refresh();
    if (nR >= 0) cmd_pkg("upgrade");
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
    else if (!strcmp(sub, "refresh")) cmd_refresh();
    else if (!strcmp(sub, "update")) { cmd_refresh(); if (nR >= 0) { int n = upgradable(1); print(n ? "pkg: sudo pkg upgrade installs them\n" : "pkg: every package is up to date\n"); sys_update(0); } }
    else if (!strcmp(sub, "upgrade") && !strcmp(rest, "kittix")) { if (need_root()) sys_update(1); }
    else if (!strcmp(sub, "upgrade")) { cmd_upgrade(); if (users[current_user].is_superuser) sys_update(1); }
    else if (!strcmp(sub, "search")) cmd_search(rest);
    else if (!strcmp(sub, "clean")) cmd_clean();
    else print("usage: pkg refresh | update | search <words> | install <name or file.kpkg>\n"
               "       pkg upgrade [kittix]   (kittix: only the system, not the packages)\n"
               "       pkg remove [-f] <name> | list | info <name or file> | verify [name] | clean\n"
               "       pkg make <name> <version> <program> [description]   (packages a program you built)\n");
}
