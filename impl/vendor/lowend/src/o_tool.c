/* o_tool.c - see o_tool.h. */
#include "o_tool.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

const char *o_flavor_name(o_flavor f) {
    switch (f) {
    case O_GNU_AS: return "GNU as";
    case O_LLVM_MC: return "llvm-mc";
    case O_GNU_LD: return "GNU ld";
    case O_LLD: return "lld";
    }
    return "?";
}

/* What differs between the machines. */
typedef struct {
    const char *name;       /* in messages */
    const char *gnu_target; /* how the target GNU as was configured for begins */
    bool mingw;             /* whether that target must be a Windows one */
    const char *llvm_name;  /* the target's word in llvm-mc's list, with the space after it */
    const char *triple, *emulation;
    const char *names[2][3]; /* by role: the names looked up along PATH */
} mach;
static const mach machs[] = {
    [O_X86_64] = {"x86-64", "x86_64", false, "x86-64 ", "-triple=x86_64-linux-gnu", "elf_x86_64",
                  {{"as", "llvm-mc", nullptr}, {"ld", "ld.lld", nullptr}}},
    [O_AARCH64] = {"aarch64", "aarch64", false, "aarch64 ", "-triple=aarch64-linux-gnu", "aarch64linux",
                   {{"aarch64-linux-gnu-as", "llvm-mc", "as"}, {"aarch64-linux-gnu-ld", "ld.lld", "ld"}}},
    [O_X86_64_WIN] = {"x86-64 Windows", "x86_64", true, "x86-64 ", "-triple=x86_64-w64-windows-gnu", "i386pep",
                      {{"x86_64-w64-mingw32-as", "llvm-mc", "as"}, {"x86_64-w64-mingw32-ld", "ld.lld", "ld"}}},
};

#define CAT O_CAT

/* ---- a static library ---------------------------------------------------------------------- */

static size_t ar_head(char *o, const char *name, size_t len) {
    char b[61];
    (void)snprintf(b, sizeof b, "%-16s%-12s%-6s%-6s%-8s%-10u`\n", name, "0", "0", "0", "644", (unsigned)len); /* below 2^32: o_archive */
    memcpy(o, b, 60);
    return 60;
}

static void be32(char *o, size_t v) {
    for (unsigned k = 0; k < 4; k++) o[k] = (char)(v >> (24 - 8 * k) & 0xff);
}

g_err o_archive(const o_member *m, size_t n, g_arena *a, void **out, size_t *len) {
    if ((m == nullptr && n > 0) || a == nullptr || out == nullptr || len == nullptr) return G_ERR_INVALID_ARG;
    size_t index = 4 + 4 * n, total = 8 + 60, nsym = n;
    for (size_t k = 0; k < n; k++) {
        if (strlen(m[k].name) > 14 || m[k].len > UINT32_MAX / 2) return G_ERR_INVALID_ARG; /* name/ in 16; four-byte places */
        index += strlen(m[k].sym) + 1;
        if (m[k].sym2) index += 4 + strlen(m[k].sym2) + 1, nsym++;
        for (const char *const *s = m[k].more; s && *s; s++) index += 4 + strlen(*s) + 1, nsym++;
        total += 60 + m[k].len + (m[k].len & 1);
    }
    index += index & 1;
    total += index;
    if (total > UINT32_MAX) return G_ERR_INVALID_ARG;
    void *p;
    g_err e = g_arena_alloc(a, total, 1, &p);
    if (e != G_OK) return e;
    char *o = p, *names;
    memset(o, 0, total);
    memcpy(o, "!<arch>\n", 8);
    size_t at = 8;
    at += ar_head(o + at, "/", index);
    be32(o + at, nsym);
    char *places = o + at + 4;
    names = places + 4 * nsym;
    at += index;
    for (size_t k = 0; k < n; k++) {
        char name[17];
        const char *const *more = m[k].more;
        for (const char *s = m[k].sym; s; s = s == m[k].sym && m[k].sym2 ? m[k].sym2 : more ? *more++ : nullptr, places += 4) {
            be32(places, at);
            memcpy(names, s, strlen(s) + 1);
            names += strlen(s) + 1;
        }
        (void)snprintf(name, sizeof name, "%s/", m[k].name);
        at += ar_head(o + at, name, m[k].len);
        memcpy(o + at, m[k].bytes, m[k].len);
        at += m[k].len;
        if (m[k].len & 1) o[at++] = '\n';
    }
    *out = p;
    *len = total;
    return G_OK;
}

/* The version at s: digits, '.', digits; false when s does not start so. */
static bool version_at(const char *s, unsigned *major, unsigned *minor) {
    unsigned v[2] = {0, 0};
    for (int k = 0; k < 2; k++) {
        if (*s < '0' || *s > '9') return false;
        while (*s >= '0' && *s <= '9') {
            if (v[k] > 100000) return false;
            v[k] = v[k] * 10 + (unsigned)(*s++ - '0');
        }
        if (k == 0 && *s++ != '.') return false;
    }
    *major = v[0], *minor = v[1];
    return true;
}

/* The last space-separated word of line [s, e) that starts with a digit. */
static const char *last_number(const char *s, const char *e) {
    const char *found = nullptr;
    for (const char *p = s; p < e; p++)
        if ((p == s || p[-1] == ' ') && *p >= '0' && *p <= '9') found = p;
    return found;
}

/* Reads what a tool is from its --version text. false when it is none lowend knows. */
static bool identify(const char *text, o_flavor *fl, const char **line, size_t *linelen, unsigned *major, unsigned *minor) {
    const char *e1 = strchr(text, '\n');
    if (!e1) e1 = text + strlen(text);
    /* GNU: the first line names the program ("GNU assembler (GNU Binutils) 2.44", "GNU
     * assembler version 2.30-123.el8"); gold says "GNU gold" and is not GNU ld */
    static const struct {
        const char *head;
        o_flavor fl;
    } gnu[] = {{"GNU assembler ", O_GNU_AS}, {"GNU ld ", O_GNU_LD}};
    for (unsigned k = 0; k < 2; k++)
        if (strncmp(text, gnu[k].head, strlen(gnu[k].head)) == 0) {
            const char *v = last_number(text, e1);
            if (!v || !version_at(v, major, minor)) return false;
            *fl = gnu[k].fl, *line = text, *linelen = (size_t)(e1 - text);
            return true;
        }
    /* LLVM: a line "[Vendor ]LLVM version 19.1.7" (llvm-mc), or "[Vendor ]LLD 19.1.7
     * (compatible with GNU linkers)"; mold names itself and is not lld */
    for (const char *s = text; *s; s = *s ? s + 1 : s) {
        const char *e = strchr(s, '\n');
        if (!e) e = s + strlen(s);
        const char *p = s;
        while (*p == ' ') p++;
        const char *q = p; /* an optional vendor word */
        while (q < e && *q != ' ') q++;
        for (int skip = 0; skip < 2; skip++) {
            const char *w = skip ? (q < e ? q + 1 : e) : p;
            if (strncmp(w, "LLVM version ", 13) == 0 && version_at(w + 13, major, minor)) {
                *fl = O_LLVM_MC, *line = s, *linelen = (size_t)(e - s);
                return true;
            }
            if (strncmp(w, "LLD ", 4) == 0 && version_at(w + 4, major, minor)) {
                const char *c = strstr(w, "(compatible with GNU linkers)");
                if (!c || c > e) continue;
                *fl = O_LLD, *line = s, *linelen = (size_t)(e - s);
                return true;
            }
        }
        s = e;
    }
    return false;
}

g_err o_tool_run(const char *path, const char *const *args, g_arena *a, o_result *r, const char **why) {
    if (path == nullptr || args == nullptr || a == nullptr || r == nullptr || why == nullptr) return G_ERR_INVALID_ARG;
    size_t n = 0;
    while (args[n]) n++;
    void *p;
    if (g_arena_alloc(a, (n + 2) * sizeof(char *), alignof(char *), &p) != G_OK) return G_ERR_NOMEM;
    const char **argv = p;
    argv[0] = path;
    memcpy(argv + 1, args, (n + 1) * sizeof *args);
    return o_spawn(path, argv, O_TOOL_OUT_MAX, a, r, why);
}

/* path, or path with what a program's name ends in here, when that is a program; else null. */
static const char *program(g_arena *a, const char *path, bool *nomem) {
    if (o_is_file(path, true)) return path;
    if (!*o_program_end()) return nullptr;
    const char *full = CAT(a, path, o_program_end());
    if (!full) *nomem = true;
    return full && o_is_file(full, true) ? full : nullptr;
}

/* path_var's absolute entries in turn: the first executable dir/name; nullptr if none. */
static const char *search(g_arena *a, const char *name, const char *path_var, bool *nomem) {
    for (const char *s = path_var ? path_var : ""; *s;) {
        const char *e = strchr(s, o_path_sep());
        if (!e) e = s + strlen(s);
        if (o_is_absolute(s)) {
            size_t dl = (size_t)(e - s), nl = strlen(name);
            void *p;
            if (g_arena_alloc(a, dl + nl + 2, 1, &p) != G_OK) {
                *nomem = true;
                return nullptr;
            }
            char *c = p;
            memcpy(c, s, dl);
            c[dl] = o_path_sep() == ';' ? '\\' : '/';
            memcpy(c + dl + 1, name, nl + 1);
            const char *found = program(a, c, nomem);
            if (found || *nomem) return found;
        }
        s = *e ? e + 1 : e;
    }
    return nullptr;
}

static char *u2s(char *b, unsigned v) {
    char t[16];
    int n = 0;
    do t[n++] = (char)('0' + v % 10), v /= 10;
    while (v);
    for (int k = 0; k < n; k++) b[k] = t[n - 1 - k];
    b[n] = '\0';
    return b;
}

/* Runs path --version and reads what it is; *why when it is not a tool for role. */
static g_err probe(o_role role, o_machine machine, const char *path, g_arena *a, o_tool *out, const char **why) {
    o_result r;
    g_err e = o_tool_run(path, (const char *const[]){"--version", nullptr}, a, &r, why);
    if (e != G_OK || *why) return e;
    if (!r.exited || r.status != 0) {
        *why = CAT(a, path, " --version failed; it said: ", r.out);
        return *why ? G_OK : G_ERR_NOMEM;
    }
    o_flavor fl;
    const char *line;
    size_t ll;
    unsigned major, minor;
    if (!identify(r.out, &fl, &line, &ll, &major, &minor)) {
        *why = CAT(a, path, " is not GNU as, llvm-mc, GNU ld or lld; its --version said: ", r.out);
        return *why ? G_OK : G_ERR_NOMEM;
    }
    o_role is = fl == O_GNU_AS || fl == O_LLVM_MC ? O_ROLE_AS : O_ROLE_LD;
    if (is != role) {
        *why = CAT(a, path, " is ", o_flavor_name(fl), ", ", is == O_ROLE_AS ? "an assembler" : "a linker", ", not ",
                   role == O_ROLE_AS ? "an assembler" : "a linker");
        return *why ? G_OK : G_ERR_NOMEM;
    }
    /* the target: an assembler for another machine would take nothing lowend writes */
    const mach *mc = &machs[machine];
    if (fl == O_GNU_AS) {
        static const char said[] = "configured for a target of `";
        const char *c = strstr(r.out, said);
        const char *end = c ? strchr(c + sizeof said - 1, '\'') : nullptr, *w = c ? strstr(c, "-mingw32") : nullptr;
        if (!c || strncmp(c + sizeof said - 1, mc->gnu_target, strlen(mc->gnu_target)) != 0 || mc->mingw != (w && end && w < end)) {
            *why = CAT(a, path, " is GNU as for another target than ", mc->name, "; its --version said: ", r.out);
            return *why ? G_OK : G_ERR_NOMEM;
        }
    } else if (fl == O_LLVM_MC) {
        bool has = false;
        for (const char *c = strstr(r.out, "\n"); c && !has; c = strstr(c + 1, "\n")) {
            const char *w = c + 1;
            while (*w == ' ') w++;
            has = strncmp(w, mc->llvm_name, strlen(mc->llvm_name)) == 0;
        }
        if (!has) {
            *why = CAT(a, path, " is llvm-mc without the ", mc->name, " target; its --version said: ", r.out);
            return *why ? G_OK : G_ERR_NOMEM;
        }
    }
    bool gnu = fl == O_GNU_AS || fl == O_GNU_LD;
    unsigned want_major = gnu ? 2 : 9, want_minor = gnu ? 26 : 0;
    char b1[16], b2[16];
    if (major < want_major || (major == want_major && minor < want_minor)) {
        *why = CAT(a, path, " is ", o_flavor_name(fl), " ", u2s(b1, major), ".", u2s(b2, minor), ", older than the ",
                   gnu ? "2.26 of GNU binutils" : "9 of LLVM", " lowend needs");
        return *why ? G_OK : G_ERR_NOMEM;
    }
    void *p;
    if (g_arena_alloc(a, ll + 1, 1, &p) != G_OK) return G_ERR_NOMEM;
    memcpy(p, line, ll);
    ((char *)p)[ll] = '\0';
    const char *own = CAT(a, path); /* the caller's string may not outlive the tool */
    if (!own) return G_ERR_NOMEM;
    *out = (o_tool){.role = role, .machine = machine, .flavor = fl, .path = own, .version = p, .major = major, .minor = minor};
    return G_OK;
}

/* A value given or read from the environment: a path when it holds a slash, else a name. */
static g_err from_value(o_role role, o_machine machine, const char *value, const char *what, const char *path_var,
                        g_arena *a, o_tool *out, const char **why) {
    bool nomem = false;
    const char *path = o_is_path(value) ? value : search(a, value, path_var, &nomem);
    const char *found = path ? program(a, path, &nomem) : nullptr;
    if (nomem) return G_ERR_NOMEM;
    if (!path) {
        *why = CAT(a, "no ", value, " along PATH (", what, ")");
        return *why ? G_OK : G_ERR_NOMEM;
    }
    if (!found) {
        *why = CAT(a, path, " (", what, ") is not an executable file");
        return *why ? G_OK : G_ERR_NOMEM;
    }
    return probe(role, machine, found, a, out, why);
}

g_err o_tool_find(o_role role, o_machine machine, const char *given, const char *env, const char *path_var, g_arena *a,
                  o_tool *out, const char **why) {
    if (a == nullptr || out == nullptr || why == nullptr || (role != O_ROLE_AS && role != O_ROLE_LD) ||
        (machine != O_X86_64 && machine != O_AARCH64 && machine != O_X86_64_WIN)) return G_ERR_INVALID_ARG;
    *why = nullptr;
    const char *var = role == O_ROLE_AS ? "LOWEND_AS" : "LOWEND_LD";
    if (given && *given) return from_value(role, machine, given, "the path given", path_var, a, out, why);
    if (env && *env) return from_value(role, machine, env, var, path_var, a, out, why);
    const char *const *names = machs[machine].names[role];
    const char *first = nullptr;
    for (unsigned k = 0; k < 3 && names[k]; k++) {
        bool nomem = false;
        const char *path = search(a, names[k], path_var, &nomem);
        if (nomem) return G_ERR_NOMEM;
        if (!path) continue;
        g_err e = probe(role, machine, path, a, out, why);
        if (e != G_OK || !*why) return e;
        if (!first) first = *why; /* try the next name, but tell of the first refusal */
        *why = nullptr;
    }
    if (first) *why = first;
    else
        *why = CAT(a, "no ", role == O_ROLE_AS ? "assembler (" : "linker (", names[0], ", ", names[1],
                   ") along PATH: install GNU binutils (", machs[machine].names[O_ROLE_AS][0], ", ",
                   machs[machine].names[O_ROLE_LD][0], ") or LLVM (llvm-mc, ld.lld), or give its path in ", var);
    return *why ? G_OK : G_ERR_NOMEM;
}

/* What to add to the refusal of a GNU tool that was given a name it cannot read; "" when it could. */
static const char *lost_name(g_arena *a, const o_tool *t, const char *const *names, size_t n) {
    for (size_t k = 0; (t->flavor == O_GNU_AS || t->flavor == O_GNU_LD) && k < n; k++)
        if (!o_fits_c(names[k]))
            return CAT(a, "(", o_flavor_name(t->flavor), " reads names in the code page of this Windows, which lacks a letter of ", names[k],
                       "; llvm-mc and lld take any name)\n");
    return "";
}

/* path, or ./path when it would read as an option. */
static const char *not_option(g_arena *a, const char *path) {
    return path[0] == '-' ? CAT(a, "./", path) : path;
}

g_err o_tool_assemble(const o_tool *as, const char *in_s, const char *out_o, g_arena *a, o_result *r, const char **why) {
    if (as == nullptr || in_s == nullptr || out_o == nullptr || a == nullptr || r == nullptr || why == nullptr ||
        as->role != O_ROLE_AS)
        return G_ERR_INVALID_ARG;
    *why = nullptr;
    const char *in = not_option(a, in_s), *out = not_option(a, out_o);
    if (!in || !out) return G_ERR_NOMEM;
    g_err e;
    if (as->flavor == O_GNU_AS) {
        const char *cwd = o_cwd(a, why);
        if (!cwd) return *why ? G_OK : G_ERR_NOMEM;
        if (strchr(cwd, '=')) { /* --debug-prefix-map splits at the first '=' */
            *why = "the working directory's path holds '=', which GNU as would read apart";
            return G_OK;
        }
        const char *map = CAT(a, "--debug-prefix-map=", cwd, "=.");
        if (!map) return G_ERR_NOMEM;
        const char *args[] = {map, "-o", out, in, as->machine != O_AARCH64 ? "--64" : nullptr, nullptr};
        e = o_tool_run(as->path, args, a, r, why);
    } else {
        e = o_tool_run(as->path, (const char *const[]){machs[as->machine].triple, "-filetype=obj", "-o", out, in, nullptr}, a, r,
                       why);
    }
    if (e != G_OK || *why) return e;
    if (!r->exited || r->status != 0) {
        const char *note = lost_name(a, as, (const char *const[]){in_s, out_o}, 2);
        *why = note ? CAT(a, o_flavor_name(as->flavor), " refused ", in_s, "; it said: ", r->out, note) : nullptr;
        return *why ? G_OK : G_ERR_NOMEM;
    }
    return G_OK;
}

/* The first of paths that is an executable or readable regular file. */
static const char *first_of(const char *const *paths, size_t n, bool exec) {
    for (size_t k = 0; k < n; k++)
        if (o_is_file(paths[k], exec)) return paths[k];
    return nullptr;
}

static const char *const musl_loaders[] = {[O_X86_64] = "/lib/ld-musl-x86_64.so.1", [O_AARCH64] = "/lib/ld-musl-aarch64.so.1"};

/* The last slash of a path; on Windows a backslash is one too. */
static const char *last_slash(const char *path) {
    const char *a = strrchr(path, '/'), *b = o_path_sep() == ';' ? strrchr(path, '\\') : nullptr;
    return !a || (b && b > a) ? b : a;
}
static const char *base_of(const char *path) {
    const char *slash = last_slash(path);
    return slash ? slash + 1 : path;
}

g_err o_tool_libc_given(o_machine machine, const char *file, const char **loader, const char **why) {
    if (file == nullptr || loader == nullptr || why == nullptr) return G_ERR_INVALID_ARG;
    char magic[8] = {0};
    *why = nullptr;
    *loader = nullptr;
    FILE *f = o_fopen(file, "rb");
    size_t n = f ? fread(magic, 1, sizeof magic, f) : 0;
    if (f) (void)fclose(f);
    if (n == sizeof magic && memcmp(magic, "!<arch>\n", 8) == 0) return G_OK;
    if (machine == O_X86_64_WIN) {
        *why = "the C library given with --libc is not an import or static library that can be read (a file such as /usr/x86_64-w64-mingw32/lib/libucrt.a), nor msvcrt.dll";
        return G_OK;
    }
    if (n != sizeof magic || memcmp(magic, "\177ELF", 4) != 0) {
        *why = "the C library given with --libc is not a shared or static library that can be read (a file such as /usr/lib/x86_64-linux-musl/libc.a; glibc's shared one is libc.so.6, not libc.so)";
        return G_OK;
    }
    if (strcmp(base_of(file), "libc.so.6") != 0) *loader = musl_loaders[machine];
    else if (machine == O_AARCH64) *loader = "/lib/ld-linux-aarch64.so.1";
    else *loader = "/lib64/ld-linux-x86-64.so.2";
    return G_OK;
}

bool o_tool_libc_has(const char *file, const char *sym) {
    char head[8 + 60 + 1] = {0};
    FILE *f = file && sym ? o_fopen(file, "rb") : nullptr;
    if (!f) return false;
    bool has = false;
    /* the first member of a library is the index: a count, a place for each symbol, their names */
    if (fread(head, 1, 68, f) == 68 && memcmp(head, "!<arch>\n/ ", 10) == 0) {
        size_t len = strtoul(head + 8 + 48, nullptr, 10), want = strlen(sym) + 1;
        char *index = len < SIZE_MAX / 2 ? malloc(len + 1) : nullptr;
        if (index && fread(index, 1, len, f) == len)
            for (size_t k = 4; !has && k + want <= len; k++) has = index[k - 1] == 0 && memcmp(index + k, sym, want) == 0;
        free(index);
    }
    (void)fclose(f);
    return has;
}

g_err o_tool_libc(o_machine machine, const char **loader, const char **libc, const char **why) {
    if (loader == nullptr || libc == nullptr || why == nullptr) return G_ERR_INVALID_ARG;
    static const char *const loaders[] = {"/lib64/ld-linux-x86-64.so.2", "/lib/x86_64-linux-gnu/ld-linux-x86-64.so.2",
                                          "/usr/lib64/ld-linux-x86-64.so.2", "/usr/lib/x86_64-linux-gnu/ld-linux-x86-64.so.2"};
    static const char *const libcs[] = {"/lib/x86_64-linux-gnu/libc.so.6", "/usr/lib/x86_64-linux-gnu/libc.so.6",
                                        "/lib64/libc.so.6", "/usr/lib64/libc.so.6", "/lib/libc.so.6", "/usr/lib/libc.so.6"};
    static const char *const arm_libcs[] = {"/lib/aarch64-linux-gnu/libc.so.6", "/usr/lib/aarch64-linux-gnu/libc.so.6",
                                            "/usr/aarch64-linux-gnu/lib/libc.so.6", "/usr/aarch64-linux-gnu/lib64/libc.so.6",
                                            "/usr/aarch64-linux-gnu/sys-root/lib64/libc.so.6"};
    *why = nullptr;
    if (machine == O_X86_64_WIN) { /* by the import library lowend makes */
        *loader = *libc = nullptr;
        return G_OK;
    }
    if (machine == O_AARCH64) {
        *loader = "/lib/ld-linux-aarch64.so.1";
        *libc = first_of(arm_libcs, sizeof arm_libcs / sizeof arm_libcs[0], false);
        if (!*libc) *why = "no aarch64 libc.so.6 in /lib/aarch64-linux-gnu, /usr/lib/aarch64-linux-gnu or under /usr/aarch64-linux-gnu";
        return G_OK;
    }
    *loader = first_of(loaders, sizeof loaders / sizeof loaders[0], true);
    *libc = first_of(libcs, sizeof libcs / sizeof libcs[0], false);
    if (!*loader && o_is_file(musl_loaders[O_X86_64], false)) *loader = *libc = musl_loaders[O_X86_64];
    if (!*loader) *why = "no x86-64 glibc dynamic loader (ld-linux-x86-64.so.2) in /lib64, /lib/x86_64-linux-gnu, /usr/lib64 or /usr/lib/x86_64-linux-gnu, nor musl's /lib/ld-musl-x86_64.so.1";
    else if (!*libc) *why = "no libc.so.6 in /lib/x86_64-linux-gnu, /usr/lib/x86_64-linux-gnu, /lib64, /usr/lib64, /lib or /usr/lib";
    return G_OK;
}

static g_err link_win(const o_tool *ld, const char *const *objs, size_t nobjs, const char *exe, const char *libc, g_arena *a,
                      o_result *r, const char **why) {
    void *p;
    if (g_arena_alloc(a, (nobjs + 8) * sizeof(char *), alignof(char *), &p) != G_OK) return G_ERR_NOMEM;
    const char **args = p;
    size_t k = 0;
    args[k++] = "-m";
    args[k++] = machs[ld->machine].emulation;
    args[k++] = "--no-insert-timestamp"; /* the same program from the same input */
    args[k++] = "-o";
    if (!(args[k++] = not_option(a, exe))) return G_ERR_NOMEM;
    for (size_t i = 0; i < nobjs; i++)
        if (!(args[k++] = not_option(a, objs[i]))) return G_ERR_NOMEM;
    if (libc && !(args[k++] = not_option(a, libc))) return G_ERR_NOMEM;
    args[k] = nullptr;
    g_err e = o_tool_run(ld->path, args, a, r, why);
    if (e != G_OK || *why) return e;
    bool start = !strstr(r->out, "cannot find entry symbol"); /* a warning to GNU ld, but the program would crash */
    if (r->exited && r->status == 0 && start) return G_OK;
    if (!start) {
        (void)o_remove(exe);
        *why = CAT(a, exe, " would have no start: none of the objects defines mainCRTStartup");
    } else {
        const char *note = lost_name(a, ld, &exe, 1);
        if (note && !*note) note = lost_name(a, ld, objs, nobjs);
        *why = note ? CAT(a, o_flavor_name(ld->flavor), " refused to link ", exe, "; it said: ", r->out, note) : nullptr;
    }
    return *why ? G_OK : G_ERR_NOMEM;
}

g_err o_tool_link(const o_tool *ld, const char *const *objs, size_t nobjs, const char *exe, const char *loader,
                  const char *libc, g_arena *a, o_result *r, const char **why) {
    if (ld == nullptr || objs == nullptr || exe == nullptr || a == nullptr || r == nullptr || why == nullptr || ld->role != O_ROLE_LD ||
        (libc == nullptr && loader != nullptr))
        return G_ERR_INVALID_ARG;
    *why = nullptr;
    if (ld->machine == O_X86_64_WIN) return link_win(ld, objs, nobjs, exe, libc, a, r, why);
    const char *slash = libc ? last_slash(libc) : nullptr, *beside = nullptr;
    /* a cross libc's own loader lies beside it, where the linker would not look */
    bool musl = loader && strcmp(base_of(libc), "libc.so.6") != 0; /* no name inside to be asked for by: the file's, not its path */
    if (loader && (ld->machine == O_AARCH64 || musl) && slash) {
        void *d;
        if (g_arena_alloc(a, (size_t)(slash - libc) + 1, 1, &d) != G_OK) return G_ERR_NOMEM;
        memcpy(d, libc, (size_t)(slash - libc));
        ((char *)d)[slash - libc] = '\0';
        beside = d;
    }
    size_t n = 2 + 2 + 3 + 2 + nobjs + 4;
    void *p;
    if (g_arena_alloc(a, (n + 1) * sizeof(char *), alignof(char *), &p) != G_OK) return G_ERR_NOMEM;
    const char **args = p;
    size_t k = 0;
    args[k++] = "-m";
    args[k++] = machs[ld->machine].emulation;
    args[k++] = "-z";
    args[k++] = "noexecstack";
    if (loader) args[k++] = "-pie", args[k++] = "--dynamic-linker", args[k++] = loader;
    else args[k++] = "-static";
    args[k++] = "-o";
    if (!(args[k++] = not_option(a, exe))) return G_ERR_NOMEM;
    for (size_t i = 0; i < nobjs; i++)
        if (!(args[k++] = not_option(a, objs[i]))) return G_ERR_NOMEM;
    if (musl && beside) {
        args[k++] = "-L";
        args[k++] = beside;
        if (!(args[k++] = CAT(a, "-l:", base_of(libc)))) return G_ERR_NOMEM;
    } else if (libc) {
        if (beside) args[k++] = "-rpath-link", args[k++] = beside;
        if (!(args[k++] = not_option(a, libc))) return G_ERR_NOMEM;
    }
    args[k] = nullptr;
    g_err e = o_tool_run(ld->path, args, a, r, why);
    if (e != G_OK || *why) return e;
    if (!r->exited || r->status != 0) {
        *why = CAT(a, o_flavor_name(ld->flavor), " refused to link ", exe, "; it said: ", r->out,
                   loader || !libc ? "" : "(the static library of glibc also asks for parts of a C compiler; that of musl does not)\n");
        return *why ? G_OK : G_ERR_NOMEM;
    }
    if (strstr(r->out, "cannot find entry symbol")) { /* only a warning to both linkers, but the program would crash */
        (void)o_remove(exe);
        *why = CAT(a, exe, " would have no start: none of the objects defines _start");
        return *why ? G_OK : G_ERR_NOMEM;
    }
    return G_OK;
}
