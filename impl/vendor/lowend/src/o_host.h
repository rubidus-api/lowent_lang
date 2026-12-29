/* o_host.h - what the tool needs of the machine it runs on: files, the command line, other programs.
 *
 * Internal header; the library uses none of it. Names of files, arguments and environment values are
 * UTF-8 everywhere. On POSIX hosts that is what they are; on Windows they are turned to and from the
 * system's UTF-16 here, so that a path may hold a space or any letter. Elsewhere files work as C has
 * them and no program can be started.
 */
#ifndef O_HOST_H
#define O_HOST_H

#include "g_base.h"

#include <stdio.h>

/* At the start of main: the arguments as UTF-8, and stdout and stderr that write '\n' as it is. */
void o_host_begin(int *argc, char ***argv);

/* fopen, remove and getenv. The value is in the arena; null when unset or memory runs out. */
FILE *o_fopen(const char *path, const char *mode);
int o_remove(const char *path);
const char *o_getenv(const char *name, g_arena *a);

/* Whether path is a regular file that can be read; or, with program, be run. */
bool o_is_file(const char *path, bool program);

/* The working directory, in the arena; null with *why, or with null when memory runs out. */
const char *o_cwd(g_arena *a, const char **why);

/* How PATH is written here: what goes between its entries, whether an entry is absolute, whether a
 * value is a path and not a name, and what the name of a program ends in ("" or ".exe"). */
char o_path_sep(void);
bool o_is_absolute(const char *path);
bool o_is_path(const char *value);
const char *o_program_end(void);

/* Whether a program that reads its arguments as C does gets s whole: on Windows only when every letter is in
 * the system's code page. */
bool o_fits_c(const char *s);

typedef struct {
    bool exited;     /* ended by exit, with status; else killed by signal */
    int status;
    int signal;
    const char *out; /* stdout and stderr, at most the max bytes asked for, NUL-ended */
    size_t len;
} o_result;

/* Starts the program path with argv (its own name first, null-ended), as src/o_tool.h says of
 * o_tool_run, and waits for it, keeping max bytes of what it writes. *why is null when it ran. */
[[nodiscard]] g_err o_spawn(const char *path, const char *const *argv, size_t max, g_arena *a, o_result *r, const char **why);

/* Joins n strings into one in the arena; null when memory runs out. */
char *o_cat(g_arena *a, const char *const *parts, size_t n);
#define O_CAT(a, ...) o_cat(a, (const char *const[]){__VA_ARGS__}, sizeof((const char *const[]){__VA_ARGS__}) / sizeof(const char *))

#endif /* O_HOST_H */
