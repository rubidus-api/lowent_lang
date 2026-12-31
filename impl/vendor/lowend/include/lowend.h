/* lowend.h - the one public header of lowend: G-IR text in; a verdict, optimised G-IR text or
 * x86-64 or aarch64 assembly text out, for Linux or Windows. C99 and later, and C++.
 *
 *     lowend_result r;
 *     if (lowend_assemble(gir, len, NULL, &r) == LOWEND_OK) fwrite(r.text, 1, r.len, out);
 *     else fputs(r.messages ? r.messages : "out of memory\n", stderr);
 *     lowend_result_free(&r);
 *
 * The functions read no file and no environment, start no process and keep no state: any number
 * of threads may call them at once, and the same input always gives the same text.
 */
#ifndef LOWEND_H
#define LOWEND_H

#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

#define LOWEND_VERSION_MAJOR 0
#define LOWEND_VERSION_MINOR 3
#define LOWEND_VERSION_PATCH 0

typedef enum {
    LOWEND_OK = 0,
    LOWEND_BAD_INPUT = 1,    /* the text does not read, or the module breaks a rule of G-IR */
    LOWEND_UNSUPPORTED = 2,  /* a sound module that lowend cannot compile */
    LOWEND_NO_MEMORY = 3,
    LOWEND_BAD_ARGUMENT = 4, /* a null pointer, or options that make no sense */
    LOWEND_INTERNAL = 5      /* a fault of lowend, caught by its own checks: please report it */
} lowend_status;

/* Set size, and level too: a structure of zeros asks for level 0. A later version may add
 * members at the end; size tells it which ones the caller knows, and the others are zero. */
typedef struct {
    size_t size;                 /* sizeof(lowend_options) */
    int level;                   /* 0: translate as written; 1: optimise */
    const char *const *disabled; /* names of passes to leave out at level 1, or NULL */
    size_t ndisabled;
    const char *file_name;       /* what messages call the input; NULL: "input" */
    const char *target;          /* the machine lowend_assemble writes for: "x86-64", "aarch64" (Linux
                                  * both) or "x86-64-windows"; NULL: "x86-64" */
    int no_places;               /* 1: forget the places (file, line, function) of the text: smaller code and
                                  * data, traps that give their reason only and no line numbers */
} lowend_options;

/* Every string ends in a zero byte and is NULL when there is nothing to say. */
typedef struct {
    char *text;     /* what was asked for, on LOWEND_OK; NULL from lowend_check */
    size_t len;     /* its length, without the zero byte */
    char *messages; /* why not: lines `FILE:LINE:COL: reason` or `FILE: @function: reason` */
    char *drops;    /* the run-time checks the optimiser proved needless, one a line */
} lowend_result;

/* gir[0..len) is the text; it needs no zero byte. options may be NULL: level 1, every pass.
 * What *result held before is not looked at. It is set in every case, and lowend_result_free
 * releases it in every case. */

/* Reads and verifies. */
lowend_status lowend_check(const char *gir, size_t len, const lowend_options *options, lowend_result *result);
/* Reads, verifies and optimises; the text is canonical G-IR. */
lowend_status lowend_optimize(const char *gir, size_t len, const lowend_options *options, lowend_result *result);
/* Reads, verifies, optimises and compiles; the text is assembly for GNU as and llvm-mc,
 * for options->target on Linux.
 * Every function and data symbol of the module is global in it. */
lowend_status lowend_assemble(const char *gir, size_t len, const lowend_options *options, lowend_result *result);

/* Releases the strings and sets *result to zeros. NULL and a freed result are fine. */
void lowend_result_free(lowend_result *result);

/* "MAJOR.MINOR.PATCH" of the library linked. */
const char *lowend_version(void);

#ifdef __cplusplus
}
#endif

#endif /* LOWEND_H */
