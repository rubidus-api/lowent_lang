/* o_tool.h - the outside tools lowend starts: an assembler and a linker.
 *
 * Internal header. lowend writes assembly text and leaves the object file to an assembler
 * and the executable to a linker, both found and started here, without a shell:
 *
 *   - o_tool_find finds one. The order: a path the caller gives, then the value of the
 *     environment variable the caller read (LOWEND_AS or LOWEND_LD), then the names in turn
 *     (as, llvm-mc; ld, ld.lld; for aarch64 aarch64-linux-gnu-as, llvm-mc, as;
 *     aarch64-linux-gnu-ld, ld.lld, ld; for Windows the same with x86_64-w64-mingw32-) along PATH, whose entries are taken only when absolute.
 *     A value with a slash (on Windows also a backslash or a colon) is a path; one without is a name
 *     looked up along PATH. On Windows either may leave out .exe.
 *   - What a tool is comes from its --version text, never from its name (an `ld` may be
 *     lld): GNU as, llvm-mc, GNU ld or lld, from the version 2.26 of GNU binutils (quoted
 *     symbol names, R_X86_64_REX_GOTPCRELX) or 9 of LLVM. These floors are untested: only
 *     the versions on the machine the tests run on are. Any LLVM tool whose text says
 *     "LLVM version" is taken for llvm-mc. An assembler must say it builds code for the
 *     machine asked for (GNU as: configured for it; llvm-mc: the target registered); the
 *     linker's target is not read here.
 *   - o_tool_run starts a tool by its path with the arguments as they are, stdin from
 *     /dev/null and an environment of LC_ALL=C alone (its messages stay in one language and
 *     nothing of the caller's environment leaks in: a tool that needs LD_LIBRARY_PATH or a
 *     wrapper that needs PATH fails, and the refusal shows what it wrote; on Windows SystemRoot, TEMP and
 *     TMP are given too, without which programs do not start there). Its stdout and
 *     stderr come back together, the first O_TOOL_OUT_MAX bytes.
 *
 * The library reads no environment variable itself: the caller hands in the values. Tools
 * are started on POSIX hosts and on Windows (src/o_host.h); elsewhere every call refuses with the reason.
 */
#ifndef O_TOOL_H
#define O_TOOL_H

#include "g_base.h"
#include "o_host.h"

enum { O_TOOL_OUT_MAX = 4096 };

typedef enum { O_ROLE_AS, O_ROLE_LD } o_role;
typedef enum { O_GNU_AS, O_LLVM_MC, O_GNU_LD, O_LLD } o_flavor;

/* The machine the code is for: Linux, but for the last, Windows. */
typedef enum { O_X86_64, O_AARCH64, O_X86_64_WIN } o_machine;

typedef struct {
    o_role role;
    o_machine machine;
    o_flavor flavor;
    const char *path;    /* as it was found; in the arena */
    const char *version; /* the line of --version that named it; in the arena */
    unsigned major, minor;
} o_tool;

/* "GNU as", "llvm-mc", "GNU ld" or "lld". */
const char *o_flavor_name(o_flavor f);

/* Finds the tool for role and machine (see above). given and env may be null or empty, path_var the
 * value of PATH (may be null). *why is null when *out was found, else what went wrong and
 * what to install or set; G_OK either way. G_ERR_NOMEM when memory runs out. */
[[nodiscard]] g_err o_tool_find(o_role role, o_machine machine, const char *given, const char *env, const char *path_var, g_arena *a,
                                o_tool *out, const char **why);

/* Starts path with args (null-ended, not counting the program's own name) and waits for it.
 * *why is null when it ran (whatever its status), else why it could not be started. */
[[nodiscard]] g_err o_tool_run(const char *path, const char *const *args, g_arena *a, o_result *r, const char **why);

/* Assembles the text in in_s, for as->machine, into the object out_o with the assembler as. *why is
 * null when the object was written, else why not (with what the assembler said). The
 * object holds no path of the host: GNU as is told to write the working directory as `.`.
 * A path starting with '-' is passed as ./path, never as an option. */
[[nodiscard]] g_err o_tool_assemble(const o_tool *as, const char *in_s, const char *out_o, g_arena *a, o_result *r,
                                    const char **why);

/* What a file given as the C library is: glibc by its name (libc.so.6), any other shared object musl,
 * whose loader is /lib/ld-musl-MACHINE.so.1; a static library makes a static program, without a
 * loader (*loader null). *why null when it is one of them. */
[[nodiscard]] g_err o_tool_libc_given(o_machine machine, const char *file, const char **loader, const char **why);
/* Whether the library file defines sym, by its index. */
bool o_tool_libc_has(const char *file, const char *sym);

/* Finds the machine's glibc: its dynamic loader and libc.so.6, in the places distributions keep
 * them. On x86-64 *loader is the file found, first at its ABI path, /lib64/ld-linux-x86-64.so.2;
 * on aarch64 it is always the ABI path, /lib/ld-linux-aarch64.so.1, though libc may be a cross
 * compiler's (/usr/aarch64-linux-gnu/lib): the program is to run on that machine, or under
 * `qemu-aarch64 -L /usr/aarch64-linux-gnu`. On x86-64 without glibc it is musl's loader,
 * which is also its library. *why null when both were found. lowend links libc.so.6 itself, so the machine needs no development files. */
[[nodiscard]] g_err o_tool_libc(o_machine machine, const char **loader, const char **libc, const char **why);

/* One object of a static library, with the symbol that asks for it, or two (sym2 null: one). */
typedef struct {
    const char *name, *sym, *sym2;
    const char *const *more; /* null, or further symbols up to a null */
    const void *bytes;
    size_t len;
} o_member;

/* The bytes of the static library (an `ar` file with an index) of n members, in the arena: a linker
 * takes from it only the members whose symbol nothing before it defines. */
[[nodiscard]] g_err o_archive(const o_member *m, size_t n, g_arena *a, void **out, size_t *len);

/* Links objs into the executable exe, position-independent unless static, with the linker ld, for
 * ld->machine (-m elf_x86_64, aarch64linux or i386pep, which both GNU ld and lld take), against libc with loader as the program
 * interpreter; with loader null into a static one. For Windows there is no loader. libc is null when the objects
 * hold all there is: o_import_members for Windows, or a program without libc. *why null when exe was written, else why not with what the linker said. */
[[nodiscard]] g_err o_tool_link(const o_tool *ld, const char *const *objs, size_t nobjs, const char *exe,
                                const char *loader, const char *libc, g_arena *a, o_result *r, const char **why);

#endif /* O_TOOL_H */
