/* lowend_main.c - the command-line tool. check, opt and asm are the functions of lowend.h.
 *
 *   lowend check FILE...                  read and verify each file
 *   lowend fmt [--check] FILE             print the canonical text; with --check, say
 *                                        whether the file already is that text
 *   lowend run [--steps N] FILE @F [ARG]...
 *                                        run function F with one ARG per parameter (the
 *                                        state token takes none) and print each result on
 *                                        its own line
 *   lowend asm FILE [-o OUT.s]            compile the module to assembly text, every
 *                                        function and data symbol global (stdout by default)
 *   lowend build FILE [@F] -o EXE [OBJECT]...
 *                                        compile the module, assemble it and link it with the
 *                                        objects into the position-independent executable EXE;
 *                                        with @F a program that calls F with its arguments
 *                                        and prints the results, else one that starts at the
 *                                        module's exported @main, as C does
 *
 * With @F build adds to the module the function __lw_entry, through which the runtime calls F, and
 * the data __lw_entry_sig describing F (src/g_entry.h); those two and the functions marked
 * export (which C calls by their prototypes) are the module's only global symbols. What the
 * objects do not define of _start, __lw_trap and (with @F) main comes from src/rt/, compiled each time. The
 * assembler and linker are found as src/o_tool.h says, from LOWEND_AS, LOWEND_LD and PATH;
 * build says which it used, with their versions, on stdout. Its own files EXE.lw.s,
 * EXE.lw.o and EXE.lw.a are removed once EXE is linked.
 *
 * asm and build write for x86-64 Linux unless --target aarch64 or x86-64-windows is given, whatever the
 * machine they run on; docs/manual/tool.md says what the other two do not take.
 *
 * build links with the machine's glibc (musl where there is none), or with the C library --libc names:
 * a static library makes a static program. With --libc none there is no C library: a Linux program calls the
 * kernel, a Windows program kernel32.dll.
 *
 * opt, asm and build optimise (-O1) unless -O0 is given, which translates the module as written.
 *
 * Messages go to stderr as `FILE:LINE:COL: reason` for reading errors and `FILE: @f: node k
 * ...: reason` for broken rules. An integer ARG is written as the text writes integers
 * (decimal, negative decimal or 0x hex, in the parameter's width), a float ARG as a hex float
 * (0x1.8p+0, inf, nan, -0x0p+0) or an integer. Results are printed in the text's canonical
 * spelling; a ptr result as its address. `run` takes no ptr parameters.
 *
 * Exit status: 0 done (check: no errors; fmt --check: canonical); 1 a file does not read or
 * verify, or fmt --check found other text; 2 wrong usage or a file that cannot be read; for
 * run, a trap with a code exits with the trap's exit value (its message on stderr), and any
 * other end (a trap without a code, a broken memory precondition, a limit, a call to an
 * extern) exits with 3 and says why. `--steps 0` runs without a step limit; the default is
 * 100 000 000 nodes. asm and build exit with 1 when a function cannot be compiled (the
 * function and the reason are told), build with 4 when a tool is missing or fails (with what
 * it said).
 */
#include "api.h"
#include "g_ir.h"
#include "g_entry.h"
#include "g_pass.h"
#include "g_run.h"
#include "g_text.h"
#include "l_x64.h"
#include "o_import.h"
#include "o_tool.h"
#include "rt_text.inc"

#include <errno.h>
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum { EXIT_BAD_FILE = 1, EXIT_USAGE = 2, EXIT_RUN_OTHER = 3, EXIT_TOOL = 4, MAX_NO_PASS = 64 };
static_assert(EXIT_RUN_OTHER == G_RUN_EXIT_NOCODE, "a trap without a code exits as compiled code does");

static int usage(void) {
    fputs("usage: lowend check FILE...\n"
          "       lowend fmt [--check] FILE\n"
          "       lowend opt [-O0|-O1] [--no-pass NAME]... [--no-places] [--drops OUT] FILE [-o OUT.gir]\n"
          "       lowend run [--steps N] FILE @F [ARG]...\n"
          "       lowend asm [--target NAME] [-O0|-O1] [--no-pass NAME]... [--no-places] [--drops OUT] [--preserve-none] FILE [-o OUT.s]\n"
          "       lowend build [--target NAME] [--libc FILE|none] [-O0|-O1] [--no-pass NAME]... [--no-places] [--drops OUT] [--preserve-none] FILE [@F] -o EXE [OBJECT]...\n"
          "       lowend --version\n",
          stderr);
    return EXIT_USAGE;
}

static char *read_file(const char *path, size_t *n) {
    FILE *f = o_fopen(path, "rb");
    if (!f) {
        fprintf(stderr, "lowend: %s: %s\n", path, strerror(errno));
        return nullptr;
    }
    char *buf = nullptr;
    size_t cap = 0, len = 0;
    for (;;) {
        if (len == cap) {
            cap = cap ? cap * 2 : 65536;
            char *nb = realloc(buf, cap);
            if (!nb) {
                free(buf);
                fclose(f);
                fprintf(stderr, "lowend: %s: out of memory\n", path);
                return nullptr;
            }
            buf = nb;
        }
        size_t got = fread(buf + len, 1, cap - len, f);
        len += got;
        if (got == 0) break;
    }
    bool bad = ferror(f);
    fclose(f);
    if (bad) {
        fprintf(stderr, "lowend: %s: cannot be read\n", path);
        free(buf);
        return nullptr;
    }
    *n = len;
    return buf;
}

/* Writes each line of text[0..n) to stderr after "path:" (and a space when sep). */
static void prefixed(const char *path, const char *text, size_t n, bool sep) {
    size_t start = 0;
    for (size_t k = 0; k <= n; k++) {
        if (k == n || text[k] == '\n') {
            if (k > start) fprintf(stderr, "%s:%s%.*s\n", path, sep ? " " : "", (int)(k - start), text + start);
            start = k + 1;
        }
    }
}

/* Reads path into m. 0, or the exit status after saying why. With verify, checks it too. */
static int load(const char *path, g_mod *m, bool verify, char **text, size_t *len) {
    *text = read_file(path, len);
    if (!*text) {
        (void)g_mod_init(m, 64);
        return EXIT_USAGE;
    }
    g_filesink say;
    g_filesink_init(&say, stderr);
    return api_load(m, *text, *len, verify, path, &say.sink) == LOWEND_OK ? 0 : EXIT_BAD_FILE;
}

static bool write_whole(const char *path, const void *p, size_t n) {
    FILE *f = o_fopen(path, "wb");
    if (!f) {
        fprintf(stderr, "lowend: %s: %s\n", path, strerror(errno));
        return false;
    }
    bool ok = fwrite(p, 1, n, f) == n;
    if (fclose(f) != 0 || !ok) {
        fprintf(stderr, "lowend: %s: cannot write\n", path);
        return false;
    }
    return true;
}

/* A public function on the file path: its text to the file out (null: stdout), the checks left
 * out to the file drops when there is one, its messages to stderr. */
static int through_api(api_goal goal, const char *path, lowend_options *o, uint32_t xflags, const char *drops, const char *out) {
    size_t len;
    char *text = read_file(path, &len);
    if (!text) return EXIT_USAGE;
    lowend_result r;
    o->file_name = path;
    int rc = api_go(goal, text, len, o, xflags, &r) == LOWEND_OK ? 0 : EXIT_BAD_FILE;
    if (r.messages) fputs(r.messages, stderr);
    else if (rc) fprintf(stderr, "lowend: %s: out of memory\n", path);
    if (!rc && drops && !write_whole(drops, r.drops ? r.drops : "", r.drops ? strlen(r.drops) : 0)) rc = EXIT_BAD_FILE;
    if (!rc && goal != API_CHECK) {
        if (out) rc = write_whole(out, r.text, r.len) ? 0 : EXIT_BAD_FILE;
        else if (fwrite(r.text, 1, r.len, stdout) != r.len) rc = EXIT_BAD_FILE;
    }
    lowend_result_free(&r);
    free(text);
    return rc;
}

static int cmd_check(int argc, char **argv) {
    if (argc < 1) return usage();
    int rc = 0;
    for (int k = 0; k < argc; k++) {
        lowend_options o = {.size = sizeof o};
        int r = through_api(API_CHECK, argv[k], &o, 0, nullptr, nullptr);
        if (r > rc) rc = r;
    }
    return rc;
}

static int cmd_fmt(int argc, char **argv) {
    bool check = argc >= 1 && strcmp(argv[0], "--check") == 0;
    if (check) {
        argc--;
        argv++;
    }
    if (argc != 1) return usage();
    g_mod m;
    char *text;
    size_t len;
    int rc = load(argv[0], &m, false, &text, &len);
    if (rc == 0) {
        g_arena a;
        g_arena_init(&a, 0);
        g_memsink out;
        g_memsink_init(&out, &a);
        if (g_print_mod(&m, &out.sink) != G_OK) {
            fprintf(stderr, "lowend: %s: cannot print: %s\n", argv[0], g_err_name(g_sink_err(&out.sink)));
            rc = EXIT_BAD_FILE;
        } else if (check) {
            if (out.len != len || memcmp(out.data, text, len) != 0) {
                fprintf(stderr, "%s: not in canonical form (lowend fmt prints it)\n", argv[0]);
                rc = EXIT_BAD_FILE;
            }
        } else {
            fwrite(out.data, 1, out.len, stdout);
        }
        g_arena_free(&a);
    }
    g_mod_free(&m);
    free(text);
    return rc;
}

static bool parse_arg(const char *s, g_ty t, unsigned ptr_bits, g_word *w) {
    size_t n = strlen(s);
    uint64_t lo = 0, hi = 0;
    if (g_ty_is_lane(t)) { /* its lanes, lane 0 first, with commas between */
        g_ty e = g_ty_elem(t);
        unsigned bits = g_ty_bits(e, ptr_bits), cnt = g_ty_lanes(t);
        uint64_t half[2] = {0, 0};
        for (unsigned k = 0; k < cnt; k++) {
            const char *c = strchr(s, ',');
            char one[G_TEXT_NUM_MAX];
            size_t len = c ? (size_t)(c - s) : strlen(s);
            g_word v;
            if ((c == nullptr) != (k + 1 == cnt) || len >= sizeof one) return false;
            memcpy(one, s, len);
            one[len] = '\0';
            if (!parse_arg(one, e, ptr_bits, &v)) return false;
            half[k * bits / 64] |= v.lo << (k * bits % 64);
            s += len + 1;
        }
        *w = (g_word){half[0], half[1]};
        return true;
    }
    if (g_ty_is_int(t)) {
        if (!g_text_int_value(s, n, g_ty_bits(t, ptr_bits), &lo, &hi)) return false;
    } else if (g_ty_is_float(t)) {
        unsigned w2 = t == G_TY_F32 ? 32 : 64;
        if (!g_text_float_value(s, n, w2, &lo) && !g_text_float_loose(s, n, w2, &lo)) return false;
    } else {
        return false;
    }
    *w = (g_word){lo, hi};
    return true;
}

static void print_result(g_word w, g_ty t, unsigned ptr_bits) {
    char buf[G_TEXT_NUM_MAX];
    g_ty e = g_ty_elem(t);
    unsigned bits = g_ty_bits(e, ptr_bits), cnt = g_ty_lanes(t);
    for (unsigned k = 0; k < cnt; k++) { /* one value, or the lanes with commas between */
        uint64_t half = k * bits < 64 ? w.lo : w.hi, lo = bits < 64 ? half >> (k * bits % 64) & ((1ull << bits) - 1) : half;
        if (cnt == 1) lo = w.lo;
        if (g_ty_is_float(e)) g_text_float(buf, lo, e == G_TY_F32 ? 32 : 64);
        else g_text_int(buf, lo, cnt == 1 ? w.hi : 0, bits);
        printf("%s%s", k ? "," : "", buf);
    }
    printf("\n");
}

/* Where node n comes from, when it has a location, else nothing, into s. */
static void where(const g_mod *m, uint32_t n, g_sink *s) {
    if (n == G_NONE || n >= m->nodes.len) return;
    g_put_loc(m, g_mod_node(m, (g_node){n})->loc, s);
}

static int cmd_run(int argc, char **argv) {
    uint64_t steps = 100000000;
    if (argc >= 2 && strcmp(argv[0], "--steps") == 0) {
        char *end;
        errno = 0;
        steps = strtoull(argv[1], &end, 10);
        if (errno || *end || argv[1][0] == '-' || !argv[1][0]) return usage();
        argc -= 2;
        argv += 2;
    }
    if (argc < 2) return usage();
    const char *path = argv[0], *fname = argv[1][0] == '@' ? argv[1] + 1 : argv[1];
    g_mod m;
    char *text;
    size_t len;
    int rc = load(path, &m, true, &text, &len);
    g_runner r;
    bool have_runner = false;
    g_sym fn;
    const g_ftypeinfo *ft = nullptr;
    g_word args[64] = {0}, res[64];
    uint32_t nargs = 0;
    if (rc) goto done;
    if (g_mod_find_sym(&m, fname, strlen(fname), &fn) != G_OK || g_mod_sym(&m, fn)->kind != G_SK_FUNC) {
        fprintf(stderr, "lowend: %s: no function @%s\n", path, fname);
        rc = EXIT_USAGE;
        goto done;
    }
    ft = g_mod_ftypeinfo(&m, (g_ftype){g_mod_sym(&m, fn)->ftype});
    if (ft->nparams > 64 || ft->nres > 64) {
        fprintf(stderr, "lowend: @%s: more than 64 parameters or results\n", fname);
        rc = EXIT_USAGE;
        goto done;
    }
    int given = argc - 2;
    for (uint32_t k = 0; k < ft->nparams; k++) {
        g_ty t = g_mod_ftype_param(&m, ft, k);
        if (t == G_TY_ST) continue;
        if (t == G_TY_PTR) {
            fprintf(stderr, "lowend: @%s: parameter %u is ptr; run takes numbers only\n", fname, k);
            rc = EXIT_USAGE;
            goto done;
        }
        if ((int)nargs >= given) {
            nargs++;
            continue;
        }
        if (!parse_arg(argv[2 + nargs], t, m.ptr_bits, &args[k])) {
            fprintf(stderr, "lowend: @%s: argument %u '%s' is not an %s value\n", fname, nargs + 1, argv[2 + nargs],
                    g_ty_name(t));
            rc = EXIT_USAGE;
            goto done;
        }
        nargs++;
    }
    if ((int)nargs != given) {
        fprintf(stderr, "lowend: @%s takes %u argument(s), %d given\n", fname, nargs, given);
        rc = EXIT_USAGE;
        goto done;
    }
    if (g_run_init(&r, &m) != G_OK) {
        fprintf(stderr, "lowend: %s: cannot run\n", path);
        rc = EXIT_BAD_FILE;
        goto done;
    }
    have_runner = true;
    g_run_out out;
    g_run_limits lim = {steps, 0, 0};
    g_err e = g_run_call(&r, fn, args, ft->nparams, res, ft->nres, &lim, &out);
    if (e != G_OK) {
        fprintf(stderr, "lowend: %s: %s\n", path, g_err_name(e));
        rc = EXIT_RUN_OTHER;
        goto done;
    }
    g_arena wa;
    g_arena_init(&wa, 0);
    g_memsink ws;
    g_memsink_init(&ws, &wa);
    where(&m, out.node, &ws.sink);
    int atn = g_sink_err(&ws.sink) == G_OK ? (int)ws.len : 0; /* the place is left out if memory ran out */
    const char *at = atn ? ws.data : "";
    const char *op = out.node != G_NONE ? g_op_name((g_op)g_mod_node(&m, (g_node){out.node})->op) : "";
    switch (out.end) {
    case G_RUN_RETURNED:
        for (uint32_t k = 0; k < ft->nres; k++) {
            g_ty t = g_mod_ftype_result(&m, ft, k);
            if (t != G_TY_ST) print_result(res[k], t, m.ptr_bits);
        }
        rc = 0;
        break;
    case G_RUN_TRAPPED:
    {
        g_arena ta;
        g_arena_init(&ta, 0);
        g_memsink tt;
        g_memsink_init(&tt, &ta);
        g_trap_text(&m, out.trap, out.node, &tt.sink);
        fputs("lowend: ", stderr); /* every byte, a zero in the message too, as the record has it */
        fwrite(tt.data, 1, tt.len, stderr);
        fputc('\n', stderr);
        g_arena_free(&ta);
        rc = out.trap != G_NONE ? g_mod_trapinfo(&m, (g_trap){out.trap})->exit_value : G_RUN_EXIT_NOCODE;
        break;
    }
    case G_RUN_FACT: {
        const g_factinfo *f = g_vec_at(&m.facts, g_mod_node(&m, (g_node){out.node})->aux);
        fprintf(stderr, "lowend: the fact with cert=%" PRIu32 " is false%.*s\n", f->cert, atn, at);
        rc = EXIT_RUN_OTHER;
        break;
    }
    case G_RUN_MEMORY:
        fprintf(stderr, "lowend: '%s' broke the memory precondition: %s%.*s\n", op, g_run_why_text(out.why), atn, at);
        rc = EXIT_RUN_OTHER;
        break;
    default:
        fprintf(stderr, "lowend: %s%s%s%s%.*s\n", g_run_end_name(out.end), out.node != G_NONE ? " at '" : "", op,
                out.node != G_NONE ? "'" : "", atn, at);
        rc = EXIT_RUN_OTHER;
        break;
    }
    g_arena_free(&wa);
done:
    if (have_runner) g_run_free(&r);
    g_mod_free(&m);
    free(text);
    return rc;
}

/* Parses -O0 / -O1 / --no-pass NAME / --no-places / --drops OUT (and --target NAME and --preserve-none when xflags is not null,
 * for asm and build, which also take the back end's passes; and --libc FILE when libc is not). Returns 0 on ok, EXIT_USAGE on a bad
 * option or an unknown pass name. */
static int parse_opt_flags(int *argc, char ***argv, lowend_options *o, const char **dis, const char **drops, uint32_t *xflags,
                           const char **libc) {
    *drops = nullptr;
    *o = (lowend_options){.size = sizeof *o, .level = 1, .disabled = dis};
    while (*argc > 0 && (*argv)[0][0] == '-') {
        const char *flag = (*argv)[0];
        int used = 1;
        if (strcmp(flag, "-O0") == 0) {
            o->level = 0;
        } else if (strcmp(flag, "-O1") == 0) {
            o->level = 1;
        } else if (strcmp(flag, "--no-places") == 0) {
            o->no_places = 1;
        } else if (strcmp(flag, "--no-pass") == 0) {
            if (*argc < 2) return usage();
            const char *name = (*argv)[1];
            if (!api_pass_known(name, xflags != nullptr)) {
                fprintf(stderr, "lowend: unknown pass '%s'\n", name);
                return EXIT_USAGE;
            }
            if (o->ndisabled >= MAX_NO_PASS) {
                fprintf(stderr, "lowend: too many --no-pass flags\n");
                return EXIT_USAGE;
            }
            dis[o->ndisabled++] = name;
            used = 2;
        } else if (strcmp(flag, "--drops") == 0) {
            if (*argc < 2) return usage();
            *drops = (*argv)[1];
            used = 2;
        } else if (libc && strcmp(flag, "--libc") == 0) {
            if (*argc < 2) return usage();
            *libc = (*argv)[1];
            used = 2;
        } else if (xflags && strcmp(flag, "--target") == 0) {
            if (*argc < 2) return usage();
            o->target = (*argv)[1];
            if (!api_backend(o->target)) {
                fprintf(stderr, "lowend: unknown target '%s' (x86-64, aarch64, x86-64-windows)\n", o->target);
                return EXIT_USAGE;
            }
            used = 2;
        } else if (xflags && strcmp(flag, "--preserve-none") == 0) {
            *xflags |= L_F_PRESERVE_NONE;
        } else {
            return usage();
        }
        *argc -= used;
        *argv += used;
    }
    return 0;
}

static int cmd_opt(int argc, char **argv) {
    lowend_options o;
    const char *dis[MAX_NO_PASS], *drops;
    int rc = parse_opt_flags(&argc, &argv, &o, dis, &drops, nullptr, nullptr);
    if (rc) return rc;
    if (argc != 1 && !(argc == 3 && strcmp(argv[1], "-o") == 0)) return usage();
    return through_api(API_OPTIMIZE, argv[0], &o, 0, drops, argc == 3 ? argv[2] : nullptr);
}

static int cmd_asm(int argc, char **argv) {
    lowend_options o;
    const char *dis[MAX_NO_PASS], *drops;
    uint32_t xflags = 0;
    int rc = parse_opt_flags(&argc, &argv, &o, dis, &drops, &xflags, nullptr);
    if (rc) return rc;
    if (argc != 1 && !(argc == 3 && strcmp(argv[1], "-o") == 0)) return usage();
    return through_api(API_ASSEMBLE, argv[0], &o, xflags, drops, argc == 3 ? argv[2] : nullptr);
}

/* A name made of a and b, to free. */
static char *joined(const char *a, const char *b) {
    char *s = malloc(strlen(a) + strlen(b) + 1);
    if (s) memcpy(s, a, strlen(a)), memcpy(s + strlen(a), b, strlen(b) + 1);
    return s;
}

/* Puts __lw_ before the names g asks libc for: a program without libc has those functions under such names, so that
 * its own may be called write or exit. Nothing looks a name up after the passes. */
static bool own_names(g_mod *g, g_arena *a) {
    for (uint32_t s = 0; s < g->syms.len; s++) {
        g_syminfo *si = g_vec_at(&g->syms, s);
        if (si->kind != G_SK_EXTERN || (si->len > 5 && memcmp(si->name, "__lw_", 5) == 0)) continue;
        void *p;
        if (g_arena_alloc(a, si->len + 6, 1, &p) != G_OK) return false;
        char *name = p;
        memcpy(name, "__lw_", 5), memcpy(name + 5, si->name, si->len), name[si->len + 5] = '\0';
        si->name = name;
        si->len += 5;
    }
    return true;
}

/* Writes the library lib of lowend's own runtime (src/rt/) for the target of o: the start, the trap
 * routine and, for a program that calls one function, its main; for Windows also the way to the C
 * library: the Universal CRT, or msvcrt.dll when old, unless libc names the file of one.
 * With none the program has no libc: the floor of system calls takes its place, or of kernel32.dll, whose
 * functions every Windows program can call. s_path and o_path are files to work in. */
static int own_runtime(const lowend_options *o, const o_tool *as, const char *libc, bool old, bool none, bool with_main, const char *s_path, const char *o_path,
                       const char *lib, g_arena *a, const char **why) {
    bool win = as->machine == O_X86_64_WIN;
    struct part {
        const char *name, *sym;
        const unsigned char *text;
        size_t len;
        bool gir;
        const char *const *more;
    } parts[10] = {{"trap.o", "__lw_trap", rt_trap, sizeof rt_trap, true, nullptr}};
    size_t n = 1; /* a part comes before what it calls, so that one pass of the linker finds all */
    if (with_main) parts[n++] = (struct part){"main.o", "main", rt_main, sizeof rt_main, true, nullptr};
#define PART(file, symbol, text, others) (struct part){file, symbol, text, sizeof text, false, others}
    static const char *const floor[] = {"__lw_write", "__lw_exit", "__lw__exit", "__lw_fflush", "__lw_strlen", nullptr};
    if (as->machine == O_AARCH64) {
        parts[n++] = none ? PART("start.o", "_start", rt_start_none_aarch64, nullptr) : PART("start.o", "_start", rt_start_aarch64, nullptr);
        parts[n++] = PART("floor.o", "__lw_syscall", rt_floor_aarch64, floor);
        if (none) parts[n++] = PART("memcpy.o", "memcpy", rt_memcpy_aarch64, nullptr);
        if (none) parts[n++] = PART("memmove.o", "memmove", rt_memmove_aarch64, nullptr);
        if (none) parts[n++] = PART("memset.o", "memset", rt_memset_aarch64, nullptr);
    } else if (!win) {
        parts[n++] = none ? PART("start.o", "_start", rt_start_none_x86_64, nullptr) : PART("start.o", "_start", rt_start_x86_64, nullptr);
        parts[n++] = PART("floor.o", "__lw_syscall", rt_floor_x86_64, floor);
        if (none) parts[n++] = PART("memcpy.o", "memcpy", rt_memcpy_x86_64, nullptr);
        if (none) parts[n++] = PART("memmove.o", "memmove", rt_memmove_x86_64, nullptr);
        if (none) parts[n++] = PART("memset.o", "memset", rt_memset_x86_64, nullptr);
    }
    if (win && none) {
        parts[n++] = PART("start.o", "mainCRTStartup", rt_start_none_x86_64_windows, nullptr);
        parts[n++] = (struct part){"args.o", "__lw_args", rt_args, sizeof rt_args, true, nullptr};
        parts[n++] = PART("floor.o", "__lw_write", rt_floor_x86_64_windows, floor + 1);
        parts[n++] = PART("memcpy.o", "memcpy", rt_memcpy_x86_64_windows, nullptr);
        parts[n++] = PART("memmove.o", "memmove", rt_memmove_x86_64_windows, nullptr);
        parts[n++] = PART("memset.o", "memset", rt_memset_x86_64_windows, nullptr);
    } else if (win) {
        if (old) parts[n++] = PART("start.o", "mainCRTStartup", rt_start_msvcrt_x86_64_windows, nullptr);
        else parts[n++] = PART("start.o", "mainCRTStartup", rt_start_x86_64_windows, nullptr);
        static const char *const more[] = {"vfscanf", "vprintf", "vscanf", "vsprintf", "vsscanf", "vsnprintf", "_vsnprintf", "printf", "scanf", "fprintf", "fscanf",
                                           "sprintf", "sscanf", "snprintf", "_snprintf", nullptr}, *const module[] = {"__mingw_module_is_dll", nullptr};
        if (!old && !libc) parts[n++] = PART("stdio.o", "vfprintf", rt_stdio_x86_64_windows, more);
        if (!old) parts[n++] = PART("atexit.o", "atexit", rt_atexit_x86_64_windows, module);
        parts[n++] = PART("write.o", "write", rt_write_x86_64_windows, nullptr);
    }
    if (win) parts[n++] = PART("gccmain.o", "__main", rt_main_x86_64_windows, nullptr);
#undef PART
    lowend_options own = {.size = sizeof own, .level = 1, .target = o->target};
    const o_dll *dlls = old ? &o_msvcrt : o_ucrt, *dll;
    size_t ndll = !win ? 0 : libc || none ? 1 : old ? 2 : o_ucrt_count + 1, nimp = 0; /* the first is kernel32.dll; a library given with --libc has the rest */
    for (size_t k = 0; k < ndll; k++) nimp += (k ? dlls[k - 1].n : o_kernel32.n) + 3;
    void *mp;
    if (g_arena_alloc(a, (n + nimp) * sizeof(o_member), alignof(o_member), &mp) != G_OK) return EXIT_TOOL;
    o_member *m = mp;
    for (size_t k = 0, at = n; k < ndll; k++, at += dll->n + 3) {
        o_member *imp;
        dll = k ? &dlls[k - 1] : &o_kernel32;
        if (o_import_members(dll, a, &imp) != G_OK) return EXIT_TOOL;
        memcpy(m + at, imp, (dll->n + 3) * sizeof *imp);
    }
    g_filesink say;
    g_filesink_init(&say, stderr);
    for (size_t k = 0; k < n; k++) {
        bool ok = true;
        if (parts[k].gir) {
            g_mod g;
            g_memsink t;
            g_memsink_init(&t, a);
            ok = api_load(&g, (const char *)parts[k].text, parts[k].len, true, parts[k].name, &say.sink) == LOWEND_OK &&
                 api_passes(&g, &own, parts[k].name, &say.sink) == LOWEND_OK && (!none || own_names(&g, a));
            bool *exported = ok ? calloc(g.syms.len + 1, sizeof *exported) : nullptr;
            ok = exported != nullptr;
            for (uint32_t s = 0; ok && s < g.syms.len; s++) exported[s] = g_mod_sym(&g, (g_sym){s})->exported;
            ok = ok && api_compile(&g, &own, exported, 0, parts[k].name, a, &say.sink, &t.sink) == LOWEND_OK &&
                 write_whole(s_path, t.data, t.len);
            free(exported);
            g_mod_free(&g);
        } else {
            ok = write_whole(s_path, parts[k].text, parts[k].len);
        }
        if (!ok) return EXIT_BAD_FILE;
        o_result res;
        if (o_tool_assemble(as, s_path, o_path, a, &res, why) != G_OK || *why) return EXIT_TOOL;
        size_t len;
        char *obj = read_file(o_path, &len);
        if (!obj) return EXIT_BAD_FILE;
        void *kept;
        g_err e = g_arena_alloc(a, len + 1, 1, &kept);
        if (e == G_OK) memcpy(kept, obj, len);
        free(obj);
        if (e != G_OK) return EXIT_TOOL;
        m[k] = (o_member){.name = parts[k].name, .sym = parts[k].sym, .more = parts[k].more, .bytes = kept, .len = len};
    }
    void *bytes;
    size_t len;
    if (o_archive(m, n + nimp, a, &bytes, &len) != G_OK) return EXIT_TOOL;
    return write_whole(lib, bytes, len) ? 0 : EXIT_BAD_FILE;
}

static int cmd_build(int argc, char **argv) {
    lowend_options o;
    const char *dis[MAX_NO_PASS], *drops;
    uint32_t xflags = 0;
    const char *loader = nullptr, *libc = nullptr;
    int prc = parse_opt_flags(&argc, &argv, &o, dis, &drops, &xflags, &libc);
    if (prc) return prc;
    bool whole = argc >= 3 && strcmp(argv[1], "-o") == 0; /* no @F: the module has a main */
    if (!whole && (argc < 4 || strcmp(argv[2], "-o") != 0)) return usage();
    const char *path = argv[0], *fname = whole ? "main" : argv[1][0] == '@' ? argv[1] + 1 : argv[1], *exe = argv[whole ? 2 : 3];
    argv += whole ? 3 : 4; /* the objects */
    argc -= whole ? 3 : 4;
    g_mod m;
    char *text;
    size_t len;
    int rc = load(path, &m, true, &text, &len);
    g_arena a;
    g_arena_init(&a, 0);
    g_memsink t;
    g_memsink_init(&t, &a);
    g_sym fn, entry;
    const char *why = nullptr;
    char *s_path = nullptr, *o_path = nullptr, *lib = nullptr;
    if (rc) goto done;
    g_filesink say;
    g_filesink_init(&say, stderr);
    if (api_passes(&m, &o, path, &say.sink) != LOWEND_OK) {
        rc = EXIT_BAD_FILE;
        goto done;
    }
    if (drops) {
        g_memsink left;
        g_memsink_init(&left, &a);
        g_pass_put_drops(&m, &left.sink);
        if (g_sink_err(&left.sink) != G_OK || !write_whole(drops, left.data ? left.data : "", left.len)) {
            rc = EXIT_BAD_FILE;
            goto done;
        }
    }
    if (g_mod_find_sym(&m, fname, strlen(fname), &fn) != G_OK || g_mod_sym(&m, fn)->kind != G_SK_FUNC) {
        fprintf(stderr, "lowend: %s: no function @%s\n", path, fname);
        rc = EXIT_USAGE;
        goto done;
    }
    if (whole && !g_mod_sym(&m, fn)->exported) {
        fprintf(stderr, "lowend: %s: @main is not marked export, so the start cannot call it; to call a function with arguments from the command line name it: build %s @main -o %s\n", path, path, exe);
        rc = EXIT_USAGE;
        goto done;
    }
    g_memsink diag;
    g_memsink_init(&diag, &a);
    g_err ee = whole ? G_OK : g_entry_add(&m, fn, "__lw_entry", "__lw_entry_sig", &entry, &why);
    if (ee != G_OK || why) {
        fprintf(stderr, "lowend: %s: @%s: no entry: %s\n", path, fname, why ? why : g_err_name(ee));
        rc = EXIT_BAD_FILE;
        goto done;
    }
    if (g_verify(&m, &diag.sink, nullptr) != G_OK) {
        fprintf(stderr, "lowend: %s: @%s: the entry does not verify (a fault of lowend):\n", path, fname);
        prefixed(path, diag.data, diag.len, true);
        rc = EXIT_BAD_FILE;
        goto done;
    }
    bool *exported = calloc(m.syms.len + 1, sizeof *exported);
    if (!exported) {
        rc = EXIT_BAD_FILE;
        goto done;
    }
    g_sym sig;
    for (uint32_t k = 0; k < m.syms.len; k++) exported[k] = g_mod_sym(&m, (g_sym){k})->exported; /* for C */
    if (!whole) exported[entry.i] = true;
    if (!whole && g_mod_find_sym(&m, "__lw_entry_sig", strlen("__lw_entry_sig"), &sig) == G_OK) exported[sig.i] = true;
    rc = api_compile(&m, &o, exported, xflags, path, &a, &say.sink, &t.sink) == LOWEND_OK ? 0 : EXIT_BAD_FILE;
    free(exported);
    if (rc) goto done;
    s_path = joined(exe, ".lw.s");
    o_path = joined(exe, ".lw.o");
    lib = joined(exe, ".lw.a");
    if (!s_path || !o_path || !lib) {
        rc = EXIT_BAD_FILE;
        goto done;
    }
    const l_backend *be = api_backend(o.target);
    o_machine mach = be == l_a64_backend() ? O_AARCH64 : be == l_x64w_backend() ? O_X86_64_WIN : O_X86_64;
    o_tool as, ld;
    o_result res;
    const char *pv = o_getenv("PATH", &a);
    bool old = mach == O_X86_64_WIN && libc && strcmp(libc, "msvcrt.dll") == 0; /* by its name: lowend knows it */
    bool none = libc && strcmp(libc, "none") == 0;
    if (old || none) libc = nullptr;
    rc = EXIT_TOOL;
    if (o_tool_find(O_ROLE_AS, mach, nullptr, o_getenv("LOWEND_AS", &a), pv, &a, &as, &why) != G_OK || why) goto tool;
    if (o_tool_find(O_ROLE_LD, mach, nullptr, o_getenv("LOWEND_LD", &a), pv, &a, &ld, &why) != G_OK || why) goto tool;
    if (!none && ((libc ? o_tool_libc_given(mach, libc, &loader, &why) : o_tool_libc(mach, &loader, &libc, &why)) != G_OK || why)) goto tool;
    if (mach == O_X86_64_WIN && libc) old = !o_tool_libc_has(libc, "_configure_narrow_argv"); /* the start follows the library */
    if ((rc = own_runtime(&o, &as, libc, old, none, !whole, s_path, o_path, lib, &a, &why)) == EXIT_TOOL) goto tool;
    if (rc || !write_whole(s_path, t.data ? t.data : "", t.len)) {
        rc = EXIT_BAD_FILE;
        goto done;
    }
    rc = EXIT_TOOL;
    if (o_tool_assemble(&as, s_path, o_path, &a, &res, &why) != G_OK || why) goto tool;
    size_t nobj = (size_t)argc + 2;
    const char **objs = calloc(nobj, sizeof *objs);
    if (!objs) goto tool;
    objs[0] = o_path;
    for (size_t k = 0; k < (size_t)argc; k++) objs[1 + k] = argv[k];
    objs[nobj - 1] = lib; /* last: only for what the others leave out */
    g_err le = o_tool_link(&ld, objs, nobj, exe, loader, libc, &a, &res, &why);
    free(objs);
    if (none && why && (strstr(why, "undefined reference") || strstr(why, "undefined symbol")))
        fprintf(stderr, "lowend: a name is missing: with --libc none a program has none of libc's functions, only memcpy, memmove, memset and %s\n",
                mach == O_X86_64_WIN ? "those of kernel32.dll" : "__lw_syscall");
    if (le != G_OK || why) goto tool;
    (void)o_remove(s_path);
    (void)o_remove(o_path);
    (void)o_remove(lib);
    printf("lowend: built %s with %s %u.%u (%s) and %s %u.%u (%s)\n", exe, o_flavor_name(as.flavor), as.major, as.minor,
           as.path, o_flavor_name(ld.flavor), ld.major, ld.minor, ld.path);
    rc = 0;
    goto done;
tool:
    fprintf(stderr, "lowend: %s\n", why ? why : "out of memory");
done:
    free(s_path);
    free(o_path);
    free(lib);
    g_arena_free(&a);
    g_mod_free(&m);
    free(text);
    return rc;
}

int main(int argc, char **argv) {
    o_host_begin(&argc, &argv);
    if (argc < 2) return usage();
    if (strcmp(argv[1], "--version") == 0 && argc == 2) {
        printf("lowend %s\n", lowend_version());
        return 0;
    }
    if (strcmp(argv[1], "check") == 0) return cmd_check(argc - 2, argv + 2);
    if (strcmp(argv[1], "fmt") == 0) return cmd_fmt(argc - 2, argv + 2);
    if (strcmp(argv[1], "opt") == 0) return cmd_opt(argc - 2, argv + 2);
    if (strcmp(argv[1], "run") == 0) return cmd_run(argc - 2, argv + 2);
    if (strcmp(argv[1], "asm") == 0) return cmd_asm(argc - 2, argv + 2);
    if (strcmp(argv[1], "build") == 0) return cmd_build(argc - 2, argv + 2);
    return usage();
}
