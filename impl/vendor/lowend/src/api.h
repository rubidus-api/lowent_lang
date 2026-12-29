/* api.h - the steps behind lowend.h, which the command-line tool also takes one by one.
 *
 * Internal header. Each step writes why it failed to msg, as lines that begin with file.
 */
#ifndef LW_API_H
#define LW_API_H

#include "g_ir.h"
#include "l_asm.h"
#include "lowend.h"

typedef enum { API_CHECK, API_OPTIMIZE, API_ASSEMBLE } api_goal;

/* Reads gir into *m, which is initialised in every case; with verify, checks it too. */
lowend_status api_load(g_mod *m, const char *gir, size_t len, bool verify, const char *file, g_sink *msg);
/* Runs the G-IR passes. */
lowend_status api_passes(g_mod *m, const lowend_options *o, const char *file, g_sink *msg);
/* Compiles m to out. exported as in l_compile; xflags are L_F_* besides those o asks for. */
lowend_status api_compile(const g_mod *m, const lowend_options *o, const bool *exported, uint32_t xflags,
                          const char *file, g_arena *a, g_sink *msg, g_sink *out);
/* Is name a pass that --no-pass takes: one over G-IR, or (with backend) one of the back end? */
bool api_pass_known(const char *name, bool backend);
/* The back end for a target's name (null: x86-64), or null for a name lowend does not know. */
const l_backend *api_backend(const char *target);
/* The public functions, with xflags. */
lowend_status api_go(api_goal goal, const char *gir, size_t len, const lowend_options *o, uint32_t xflags,
                     lowend_result *r);

#endif /* LW_API_H */
